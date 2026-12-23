"""Use the standard library threaded HTTP server on Python 3.6 and later."""

try:
    from http.server import ThreadingHTTPServer
except ImportError:
    # ThreadingHTTPServer was added to http.server in Python 3.7.
    from http.server import HTTPServer
    from socketserver import ThreadingMixIn

    class ThreadingHTTPServer(ThreadingMixIn, HTTPServer):
        """Python 3.6 equivalent of the standard threaded HTTP server."""

        daemon_threads = True
