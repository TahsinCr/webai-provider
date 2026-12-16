pub mod sys;

use std::future::Future;
use std::mem::MaybeUninit;
use std::ptr::{null, null_mut};
use std::slice;

use webaiprovider::error::{str_view, ErrorGuard};
use webaiprovider::sys as core_sys;
use webaiprovider::{spawn_c_task, CancelToken, ProviderType, Result, Runtime};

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

pub fn list_profiles_async(
    browser_selector: Option<&str>,
) -> impl Future<Output = Result<Vec<BrowserProfile>>> + Send + 'static {
    let browser = browser_selector.map(str::to_owned);
    spawn_c_task(None, move || list_profiles(browser.as_deref()))
}

pub fn extract_cookies_async(
    provider: ProviderType,
    browser_selector: Option<&str>,
    profile_id: Option<&str>,
) -> impl Future<Output = Result<Vec<BrowserCookie>>> + Send + 'static {
    let browser = browser_selector.map(str::to_owned);
    let profile = profile_id.map(str::to_owned);
    spawn_c_task(None, move || {
        extract_cookies(provider, browser.as_deref(), profile.as_deref())
    })
}

pub fn extract_cookies_from_profile_async(
    provider: ProviderType,
    family: &str,
    cookies_path: &str,
    key_file_path: Option<&str>,
) -> impl Future<Output = Result<Vec<BrowserCookie>>> + Send + 'static {
    let family_owned = family.to_owned();
    let cookies_owned = cookies_path.to_owned();
    let key_owned = key_file_path.map(str::to_owned);
    spawn_c_task(None, move || {
        extract_cookies_from_profile(
            provider,
            &family_owned,
            &cookies_owned,
            key_owned.as_deref(),
        )
    })
}

pub fn cdp_extract_cookies_async(
    runtime: &Runtime,
    provider: ProviderType,
    cdp_http_url: &str,
    timeout_ms: u32,
    cancel_token: Option<&CancelToken>,
) -> impl Future<Output = Result<Vec<BrowserCookie>>> + Send + 'static {
    let rt = runtime.clone();
    let url = cdp_http_url.to_owned();
    let cancel_on_drop = cancel_token
        .and_then(|parent| parent.child().ok())
        .or_else(|| CancelToken::new().ok());
    let worker_cancel = cancel_on_drop.clone();

    spawn_c_task(cancel_on_drop, move || {
        cdp_extract_cookies(&rt, provider, &url, timeout_ms, worker_cancel.as_ref())
    })
}

pub fn login_interactive(
    runtime: &Runtime,
    provider: ProviderType,
    browser_selector: Option<&str>,
    profile_id: Option<&str>,
    timeout_ms: u32,
    headless: bool,
    cancel_token: Option<&CancelToken>,
) -> Result<Vec<BrowserCookie>> {
    let mut raw = unsafe { MaybeUninit::<sys::wp_browser_cookie_list_t>::zeroed().assume_init() };
    let mut err = ErrorGuard::new();
    let rc = unsafe {
        sys::wp_browser_login_interactive(
            runtime.raw(),
            provider.to_raw(),
            str_view(browser_selector.unwrap_or("")),
            str_view(profile_id.unwrap_or("")),
            timeout_ms,
            i32::from(headless),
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

pub fn login_interactive_async(
    runtime: &Runtime,
    provider: ProviderType,
    browser_selector: Option<&str>,
    profile_id: Option<&str>,
    timeout_ms: u32,
    headless: bool,
    cancel_token: Option<&CancelToken>,
) -> impl Future<Output = Result<Vec<BrowserCookie>>> + Send + 'static {
    let rt = runtime.clone();
    let browser = browser_selector.map(str::to_owned);
    let profile = profile_id.map(str::to_owned);
    let cancel_on_drop = cancel_token
        .and_then(|parent| parent.child().ok())
        .or_else(|| CancelToken::new().ok());
    let worker_cancel = cancel_on_drop.clone();

    spawn_c_task(cancel_on_drop, move || {
        login_interactive(
            &rt,
            provider,
            browser.as_deref(),
            profile.as_deref(),
            timeout_ms,
            headless,
            worker_cancel.as_ref(),
        )
    })
}
