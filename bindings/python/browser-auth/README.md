# WebAI Provider browser authentication for Python

This optional desktop package uses the native WebAI Provider libraries.
Build the repository's CMake release preset with `WP_BUILD_ADDONS=ON`.
When building from a source distribution, set `WP_CORE_LIB_DIR` to the
directory containing both static archives. The source distribution includes
the matching C headers.

Check `webaiprovider_browser_auth.has_native_addon()` after installation.
