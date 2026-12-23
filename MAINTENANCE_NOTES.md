# AID 0.4.7 readability and regression pass

Based on the previously tested 0.4.7 maintenance source. This pass renames ambiguous identifiers in the Gemini, OpenAI and environment modules, makes the centralized AID_VERSION pointer immutable, restores the existing integration tests to the distributed source, and removes a duplicated Makefile install prerequisite. Public function names, config keys, protocol and provider behavior remain unchanged.

Run `make clean && make && make test`. The test suite uses a local mock HTTP provider and exercises multiple listener types, including concurrent requests, without API credentials. Live Gemini and encrypted UDP were tested by the user on the prior maintenance build; rerun those smoke tests for this new build.

This is a staged cleanup: remaining modules still contain abbreviated identifiers and will need further review.
