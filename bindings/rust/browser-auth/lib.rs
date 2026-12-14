pub mod sys;

use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::slice;

use webaiprovider::error::{str_view, ErrorGuard};
use webaiprovider::{CancelToken, ProviderType, Result, Runtime};
use webaiprovider_sys as core_sys;

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BrowserProfile {
    pub family: String,
    pub browser: String,
    pub id: String,
    pub name: String,
    pub cookies_path: String,
    pub key_file_path: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BrowserCookie {
    pub name: String,
    pub value: String,
    pub domain: String,
    pub path: String,
    pub expires_unix: i64,
    pub secure: bool,
}

fn owned_str_copy(owned: &core_sys::wp_owned_str_t) -> String {
    if owned.data.is_null() || owned.len == 0 {
        String::new()
    } else {
        let bytes = unsafe { slice::from_raw_parts(owned.data as *const u8, owned.len) };
        String::from_utf8_lossy(bytes).into_owned()
    }
}

fn read_cookie_list(raw: &sys::wp_browser_cookie_list_t) -> Vec<BrowserCookie> {
    if raw.items.is_null() || raw.count == 0 {
        return Vec::new();
    }
    let slice_items = unsafe { slice::from_raw_parts(raw.items, raw.count) };
    slice_items
        .iter()
        .map(|entry| BrowserCookie {
            name: owned_str_copy(&entry.name),
            value: owned_str_copy(&entry.value),
            domain: owned_str_copy(&entry.domain),
            path: owned_str_copy(&entry.path),
            expires_unix: entry.expires_unix,
            secure: entry.secure != 0,
        })
        .collect()
}

pub fn abi_version() -> u32 {
    unsafe { sys::wp_browser_auth_abi_version() }
}

pub fn list_profiles(browser_selector: Option<&str>) -> Result<Vec<BrowserProfile>> {
    let mut raw = unsafe { MaybeUninit::<sys::wp_browser_profile_list_t>::zeroed().assume_init() };
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_browser_list_profiles(
            str_view(browser_selector.unwrap_or("")),
            null(),
            &mut raw,
            err.as_mut_ptr(),
        )
    };
    if rc != core_sys::WP_OK {
        unsafe { sys::wp_browser_profile_list_free(&mut raw) };
        return Err(err.into_error(rc));
    }
    let out = if raw.items.is_null() || raw.count == 0 {
        Vec::new()
    } else {
        unsafe { slice::from_raw_parts(raw.items, raw.count) }
            .iter()
            .map(|p| BrowserProfile {
                family: owned_str_copy(&p.family),
                browser: owned_str_copy(&p.browser),
                id: owned_str_copy(&p.id),
                name: owned_str_copy(&p.name),
                cookies_path: owned_str_copy(&p.cookies_path),
                key_file_path: owned_str_copy(&p.key_file_path),
            })
            .collect()
    };
    unsafe { sys::wp_browser_profile_list_free(&mut raw) };
    Ok(out)
}

pub fn extract_cookies(
    provider: ProviderType,
    browser_selector: Option<&str>,
    profile_id: Option<&str>,
) -> Result<Vec<BrowserCookie>> {
    let mut raw = unsafe { MaybeUninit::<sys::wp_browser_cookie_list_t>::zeroed().assume_init() };
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_browser_extract_cookies(
            provider.to_raw(),
            str_view(browser_selector.unwrap_or("")),
            str_view(profile_id.unwrap_or("")),
            null(),
            &mut raw,
            err.as_mut_ptr(),
        )
    };
    if rc != core_sys::WP_OK {
        unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
        return Err(err.into_error(rc));
    }
    let out = read_cookie_list(&raw);
    unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
    Ok(out)
}

pub fn extract_cookies_from_profile(
    provider: ProviderType,
    family: &str,
    cookies_path: &str,
    key_file_path: Option<&str>,
) -> Result<Vec<BrowserCookie>> {
    let mut raw = unsafe { MaybeUninit::<sys::wp_browser_cookie_list_t>::zeroed().assume_init() };
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_browser_extract_cookies_from_profile(
            provider.to_raw(),
            str_view(family),
            str_view(cookies_path),
            str_view(key_file_path.unwrap_or("")),
            null(),
            &mut raw,
            err.as_mut_ptr(),
        )
    };
    if rc != core_sys::WP_OK {
        unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
        return Err(err.into_error(rc));
    }
    let out = read_cookie_list(&raw);
    unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
    Ok(out)
}

pub fn cdp_extract_cookies(
    runtime: &Runtime,
    provider: ProviderType,
    cdp_http_url: &str,
    timeout_ms: u32,
    cancel_token: Option<&CancelToken>,
) -> Result<Vec<BrowserCookie>> {
    let mut raw = unsafe { MaybeUninit::<sys::wp_browser_cookie_list_t>::zeroed().assume_init() };
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_browser_cdp_extract_cookies(
            runtime.raw(),
            provider.to_raw(),
            str_view(cdp_http_url),
            timeout_ms,
            cancel_token.map_or(null_mut(), |c| c.raw()),
            null(),
            &mut raw,
            err.as_mut_ptr(),
        )
    };
    if rc != core_sys::WP_OK {
        unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
        return Err(err.into_error(rc));
    }
    let out = read_cookie_list(&raw);
    unsafe { sys::wp_browser_cookie_list_free(&mut raw) };
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::{c_char, c_int, c_void, CString};

    extern "C" {
        fn sqlite3_open(filename: *const c_char, pp_db: *mut *mut c_void) -> c_int;
        fn sqlite3_exec(
            db: *mut c_void,
            sql: *const c_char,
            cb: *mut c_void,
            arg: *mut c_void,
            errmsg: *mut *mut c_char,
        ) -> c_int;
        fn sqlite3_close(db: *mut c_void) -> c_int;
    }

    #[test]
    fn direct_firefox_sqlite_extraction() {
        assert_eq!(abi_version(), 1);
        let dir = std::env::temp_dir().join("wp_rust_browser_auth_test");
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let db_path = dir.join("cookies.sqlite");
        let c_path = CString::new(db_path.to_str().unwrap()).unwrap();
        let sql = CString::new(
            "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);\
             INSERT INTO moz_cookies VALUES('sessionKey','sk-rs-ff','.claude.ai','/',1893456000,1);",
        )
        .unwrap();

        unsafe {
            let mut db: *mut c_void = null_mut();
            assert_eq!(sqlite3_open(c_path.as_ptr(), &mut db), 0);
            assert_eq!(sqlite3_exec(db, sql.as_ptr(), null_mut(), null_mut(), null_mut()), 0);
            sqlite3_close(db);
        }

        let cookies = extract_cookies_from_profile(
            ProviderType::Claude,
            "firefox",
            db_path.to_str().unwrap(),
            None,
        )
        .unwrap();
        assert_eq!(cookies.len(), 1);
        assert_eq!(cookies[0].name, "sessionKey");
        assert_eq!(cookies[0].value, "sk-rs-ff");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
