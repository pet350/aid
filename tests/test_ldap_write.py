#!/usr/bin/env python3
"""Confirmed LDAP writes using real libldap and disposable TLS BER fixtures."""
import concurrent.futures
import ctypes as C
import os
from pathlib import Path
import re
import ssl
import sys
import tempfile
import threading
import time

from test_ldap_plugin import (BASE, LOOKUP, WRITER, WRITE_BASE, WRITES, BINDS, ERRORS,
                              Directory, LDAPServer, SystemLDAP, Host, module_init,
                              AD_SCHEMA, OPEN_SCHEMA_BASE, SCHEMA_WRITER,
                              certificate, invoke, independent_config)
from test_weather import Descriptor


def load(path):
    module = C.CDLL(str(Path(path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    module.aid_plugin_initialize_with_host.argtypes = [C.POINTER(C.c_void_p), C.POINTER(Host)]
    module.aid_plugin_initialize_with_host.restype = C.c_int
    return module, module.aid_plugin_get_descriptor().contents


def main():
    module, descriptor = load(sys.argv[1])
    assert descriptor.operation_count == 3 and descriptor.operations[2].flags == 19
    with tempfile.TemporaryDirectory(prefix="aid-ldap-write-") as folder:
        root = Path(folder)
        certificate(root, "cert")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(str(root / "cert.pem"), str(root / "cert.key"))
        config = root / "ldap.conf"
        config.touch(mode=0o600)
        os.environ["AID_LDAP_PLUGIN_CONFIG"] = str(config)
        os.environ.pop("AID_LDAP_PLUGIN_PASSWORD", None)
        os.environ.pop("AID_LDAP_WRITE_PASSWORD", None)
        os.environ.pop("AID_LDAP_SCHEMA_PASSWORD", None)
        with LDAPServer(("127.0.0.1", 0), Directory) as server:
            server.tls = tls
            server.starttls = False
            server.active_directory = True
            threading.Thread(target=server.serve_forever, daemon=True).start()
            system = SystemLDAP(("ldaps://127.0.0.1:{}".format(server.server_address[1])).encode(),
                                BASE, LOOKUP, b"fixture-password", str(root / "cert.pem").encode(), 3, 2)
            host = Host(C.sizeof(Host), C.pointer(system))
            base_config = "USE_SYSTEM_LDAP=Yes\n"
            write_config = ("ALLOW_WRITE=Yes\nwrite_base_dn={}\nwrite_bind_dn={}\n"
                            "write_password=write-fixture-password\n").format(WRITE_BASE.decode(), WRITER.decode())
            target = "OU=Test," + WRITE_BASE.decode()
            add = "add " + target + " | objectClass=top | objectClass=organizationalUnit | ou=Test"
            modify = "modify " + target + " | description=Updated | displayName=Test record"

            def call(state, command, expected, code=0, **kwargs):
                status, output = invoke(descriptor, state, command, operation=2, **kwargs)
                assert status == code and expected in output, (command, status, output)
                return output

            def stage(state, command, **kwargs):
                output = call(state, command, "NOT applied", **kwargs)
                return re.search(r"confirm ([0-9a-f]{32})", output).group(1)

            config.write_text(base_config)
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                call(state, add, "disabled", -1)
                call(state, "schema-attribute aidNote | oid=1.3.6.1.4.1.99999.1 | type=string | single=Yes", "schema writes disabled", -1)
            finally:
                descriptor.shutdown(state)
            for invalid in ("ALLOW_WRITE=Yes\n", "ALLOW_AI_WRITE=Yes\n", "ALLOW_SCHEMA_WRITE=Yes\n",
                            "REQUIRE_WRITE_CONFIRMATION=No\n", "ALLOW_DELETE=Yes\n", "ALLOW_RENAME=Yes\n",
                            write_config.replace(WRITER.decode(), LOOKUP.decode()),
                            write_config.replace(WRITE_BASE.decode(), BASE.decode()),
                            write_config.replace(WRITE_BASE.decode(), "OU=Outside,DC=other")):
                config.write_text(base_config + invalid)
                assert module_init(module, host)[0] != 0

            config.write_text(base_config + write_config)
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                before = len(BINDS)
                call(state, "status", "ALLOW_WRITE=Yes")
                token = stage(state, add)
                assert len(BINDS) == before and not WRITES
                call(state, "confirm " + token, "no matching", -1, session=2)
                call(state, "confirm " + "0" * 32, "no matching", -1)
                assert invoke(descriptor, state, "confirm " + token, operation=2, privileged=False)[0] != 0
                assert len(BINDS) == before
                call(state, "confirm " + token, "succeeded")
                assert BINDS[-1] == (WRITER, b"write-fixture-password")
                assert WRITES[-1] == (0x68, target.encode(), {
                    b"objectClass": [b"top", b"organizationalUnit"], b"ou": [b"Test"]})
                call(state, "confirm " + token, "no matching", -1)
                token = stage(state, modify)
                call(state, "confirm " + token, "succeeded")
                assert WRITES[-1] == (0x66, target.encode(), {
                    b"description": [b"Updated"], b"displayName": [b"Test record"]})
                before = len(WRITES)
                token = stage(state, modify)
                call(state, "cancel", "cancelled")
                call(state, "confirm " + token, "no matching", -1)
                token = stage(state, modify)
                call(state, "confirm " + token, "no matching", -1, generation=2)
                call(state, "confirm " + token, "no matching", -1)
                old_token = stage(state, add)
                new_token = stage(state, modify)
                call(state, "confirm " + old_token, "no matching", -1)
                call(state, "confirm " + new_token, "succeeded")
                assert len(WRITES) == before + 1
                before = len(BINDS)
                for invalid in (
                    "delete " + target, "modify " + WRITE_BASE.decode() + " | description=No",
                    "modify CN=Outside," + BASE.decode() + " | description=No",
                    "modify CN=Outside,OU=SandboxX," + BASE.decode() + " | description=No",
                    "modify CN=Outside,OU=Sandbox\\,DC=example,DC=org | description=No",
                    "modify OU=Relative | description=No",
                    "modify " + target + " | userPassword=secret",
                    "modify " + target + " | member=CN=Admin",
                    "modify " + target + " | description;binary=x",
                    "modify " + target + " | description=A | DESCRIPTION=B",
                    "modify " + target + " | description=x" + "\x1b",
                    "modify " + target + " | description=" + "x" * 513,
                    "add " + target + " | objectClass=group | cn=No",
                    "add " + target + " | objectClass=top | ou=Test",
                    "add " + target + " | objectClass=attributeSchema | cn=No",
                ):
                    call(state, invalid, "invalid write", -1)
                call(state, modify, "preview exceeds", -1, capacity=128)
                assert len(BINDS) == before
                token = stage(state, "modify CN=Denied," + WRITE_BASE.decode() + " | description=No")
                call(state, "confirm " + token, "did not report success", -1)
                before = len(WRITES)
                call(state, "confirm " + token, "no matching", -1)
                assert len(WRITES) == before

                token = stage(state, modify)
                with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                    results = list(pool.map(lambda _: invoke(descriptor, state, "confirm " + token,
                                                             operation=2)[0], range(8)))
                assert results.count(0) == 1 and len(WRITES) == before + 1

                # Bounded queue: 32 sessions, no eviction of a valid approval.
                for session in range(10, 42):
                    stage(state, modify, session=session)
                call(state, modify, "queue full", -1, session=42)
                for session in range(10, 42):
                    call(state, "cancel", "cancelled", session=session)
            finally:
                descriptor.shutdown(state)

            # Explicit record deletion and same-parent rename.
            config.write_text(base_config + write_config + "ALLOW_DELETE=Yes\nALLOW_RENAME=Yes\n")
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                before = len(WRITES)
                for invalid in ("delete " + WRITE_BASE.decode(), "delete " + target + " | x=y",
                                "delete CN=Schema," + WRITE_BASE.decode(),
                                "delete CN=Other,CN=Configuration," + WRITE_BASE.decode(),
                                "rename " + target + " | CN=WrongType",
                                "rename " + target + " | OU=New,DC=other",
                                "rename " + target + " | OU=New+CN=Other"):
                    call(state, invalid, "invalid write", -1)
                token = stage(state, "rename " + target + " | OU=New")
                assert len(WRITES) == before
                call(state, "confirm " + token, "succeeded")
                assert WRITES[-1] == (0x6c, target.encode(), {b"new_rdn": [b"OU=New"]})
                token = stage(state, "delete OU=New," + WRITE_BASE.decode())
                call(state, "confirm " + token, "succeeded")
                assert WRITES[-1] == (0x4a, b"OU=New," + WRITE_BASE, {})
                call(state, "confirm " + token, "no matching", -1)
            finally:
                descriptor.shutdown(state)

            # Additive schema only, with distinct credentials and server verification.
            schema_config = ("ALLOW_SCHEMA_WRITE=Yes\nschema_format=ad\nschema_base_dn={}\n"
                             "schema_bind_dn={}\nschema_password=schema-fixture-password\n"
                             "schema_oid_prefix=1.3.6.1.4.1.99999\nschema_name_prefix=aid\n"
                             ).format(AD_SCHEMA.decode(), SCHEMA_WRITER.decode())
            attribute = "schema-attribute aidNote | oid=1.3.6.1.4.1.99999.1 | type=string | single=Yes"
            auxiliary = "schema-class aidRecord | oid=1.3.6.1.4.1.99999.2 | may=aidNote"
            for format_name, schema_base in (("ad", AD_SCHEMA), ("openldap", OPEN_SCHEMA_BASE)):
                server.active_directory = format_name == "ad"
                settings = schema_config.replace("schema_format=ad", "schema_format=" + format_name).replace(AD_SCHEMA.decode(), schema_base.decode())
                config.write_text(base_config + settings)
                rc, state = module_init(module, host)
                assert rc == 0
                try:
                    before = len(WRITES)
                    call(state, "status", "ALLOW_SCHEMA_WRITE=Yes")
                    call(state, add, "disabled", -1)
                    for invalid in (attribute.replace("aidNote", "otherNote"),
                                    attribute.replace("99999.1", "99998.1"),
                                    attribute.replace("type=string", "type=raw"),
                                    auxiliary.replace("may=aidNote", "may=member"),
                                    attribute + " | description=bad'quote"):
                        call(state, invalid, "invalid write", -1)
                    for attribute_type, ad_syntax, open_syntax in (
                        ("integer", "2.5.5.9", "integerMatch"),
                        ("boolean", "2.5.5.8", "booleanMatch"),
                    ):
                        preview = call(state, attribute.replace("type=string", "type=" + attribute_type),
                                       ad_syntax if format_name == "ad" else open_syntax)
                        assert "NOT applied" in preview
                        call(state, "cancel", "cancelled")
                    token = stage(state, attribute)
                    assert len(WRITES) == before
                    call(state, "confirm " + token, "succeeded")
                    tag, dn, fields = WRITES[-1]
                    assert tag == 0x68 and dn == b"CN=aidNote," + schema_base
                    assert BINDS[-1] == (SCHEMA_WRITER, b"schema-fixture-password")
                    if format_name == "ad":
                        assert fields[b"objectClass"] == [b"attributeSchema"]
                        assert fields[b"attributeID"] == [b"1.3.6.1.4.1.99999.1"]
                        assert fields[b"attributeSyntax"] == [b"2.5.5.12"]
                        assert fields[b"isSingleValued"] == [b"TRUE"]
                    else:
                        assert fields[b"objectClass"] == [b"olcSchemaConfig"]
                        assert b"SINGLE-VALUE" in fields[b"olcAttributeTypes"][0]
                    token = stage(state, auxiliary)
                    call(state, "confirm " + token, "succeeded")
                    tag, dn, fields = WRITES[-1]
                    assert tag == 0x68 and dn == b"CN=aidRecord," + schema_base
                    if format_name == "ad":
                        assert fields[b"mayContain"] == [b"aidNote"]
                        assert fields[b"objectClassCategory"] == [b"3"]
                    else:
                        assert b"AUXILIARY MAY ( aidNote )" in fields[b"olcObjectClasses"][0]
                    call(state, "confirm " + token, "no matching", -1)
                finally:
                    descriptor.shutdown(state)
            server.active_directory = True
            config.write_text(base_config + schema_config.replace(AD_SCHEMA.decode(), "CN=Wrong," + BASE.decode()))
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                before = len(WRITES)
                token = stage(state, attribute)
                call(state, "confirm " + token, "could not be verified", -1)
                assert len(WRITES) == before
            finally:
                descriptor.shutdown(state)

            # Same write credentials and separate read bind in independent mode.
            config.write_text(independent_config(root, server) + write_config)
            rc, state = module_init(module, Host(C.sizeof(Host), None))
            assert rc == 0
            try:
                token = stage(state, modify)
                call(state, "confirm " + token, "succeeded")
            finally:
                descriptor.shutdown(state)

            # An incorrect write password must not fall back to the read bind.
            config.write_text(base_config + write_config.replace("write-fixture-password", "wrong"))
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                before = len(WRITES)
                token = stage(state, modify)
                call(state, "confirm " + token, "write bind failed", -1)
                assert len(WRITES) == before and BINDS[-1] == (WRITER, b"wrong")
            finally:
                descriptor.shutdown(state)

            # Production TTL is 120 seconds; test variant uses 2 seconds.
            if len(sys.argv) > 2:
                expiry_module, expiry_descriptor = load(sys.argv[2])
                config.write_text(base_config + write_config)
                rc, state = module_init(expiry_module, host)
                assert rc == 0
                try:
                    status, output = invoke(expiry_descriptor, state, modify, operation=2)
                    assert status == 0 and "within 2 seconds" in output
                    token = re.search(r"confirm ([0-9a-f]{32})", output).group(1)
                    before = len(BINDS)
                    time.sleep(2.1)
                    status, output = invoke(expiry_descriptor, state, "confirm " + token, operation=2)
                    assert status != 0 and "no matching" in output and len(BINDS) == before
                finally:
                    expiry_descriptor.shutdown(state)
            server.shutdown()
        assert not ERRORS, ERRORS
    print("LDAP writes: disabled defaults, scope, independent bind, exact BER, explicit confirmation,"
          " session/epoch, replay, cancel, expiry, output/queue limits, race, server refusal, rename/delete and AD/OpenLDAP schema: PASS")


if __name__ == "__main__":
    main()
