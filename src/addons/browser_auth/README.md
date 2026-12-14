# Native `browser_auth` Add-on (`libwebaiprovider_browser_auth`)

Optional desktop add-on implementing [`include/webaiprovider_addons/browser_auth.h`](../../../include/webaiprovider_addons/browser_auth.h).

- **Mobile exclusion:** Core (`libwebaiprovider`) never depends on OS keychains, DPAPI, Secret Service, or local browser SQLite databases. iOS/Android callers extract cookies from platform WebViews and pass key/value cookies directly to `wp_account_create()`.
- **Planned implementation (Phase 5):** Rust (`rookie` / offline SQLite+keychain decryption, with **zero** extra async/network stack — Chrome DevTools WebSocket transport shares `core`'s `libcurl` transport), exporting the strict C99 ABI defined in `browser_auth.h`.
