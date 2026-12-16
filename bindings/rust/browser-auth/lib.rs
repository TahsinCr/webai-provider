pub mod sys;

use std::future::Future;
use std::mem::MaybeUninit;
use std::pin::Pin;
use std::ptr::{null, null_mut};
use std::slice;

use webaiprovider::error::{str_view, ErrorGuard};
use webaiprovider::sys as core_sys;
use webaiprovider::{
    spawn_c_task, Account, AccountOptions, AsyncClient, CancelToken, Client, ClientOptions,
    ProviderType, Result, Runtime,
};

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

pub fn default_browser() -> Result<Option<String>> {
    Ok(list_profiles(None)?.into_iter().next().map(|p| p.browser))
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

fn account_from_cookies_list(
    runtime: &Runtime,
    provider: ProviderType,
    cookies: &[BrowserCookie],
    options: &AccountOptions<'_>,
) -> Result<Account> {
    Account::from_kv_iter(
        runtime,
        provider,
        cookies
            .iter()
            .filter(|c| !c.name.is_empty() && !c.value.is_empty())
            .map(|c| (c.name.as_str(), c.value.as_str())),
        options,
    )
}

/// Extension constructors on [`Account`] when `webai-provider-browser-auth` is linked.
pub trait BrowserAccountExt: Sized {
    fn default_browser() -> Result<Option<String>>;
    fn list_profiles(browser_selector: Option<&str>) -> Result<Vec<BrowserProfile>>;
    fn from_browser(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Result<Self>;
    fn from_browser_with_runtime(
        runtime: &Runtime,
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        options: &AccountOptions<'_>,
    ) -> Result<Self>;
    fn from_cdp(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
        cancel_token: Option<&CancelToken>,
    ) -> Result<Self>;
    fn from_login(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
        cancel_token: Option<&CancelToken>,
    ) -> Result<Self>;
    fn from_browser_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
    fn from_cdp_async(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
        cancel_token: Option<&CancelToken>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
    fn from_login_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
        cancel_token: Option<&CancelToken>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
}

impl BrowserAccountExt for Account {
    fn default_browser() -> Result<Option<String>> {
        default_browser()
    }

    fn list_profiles(browser_selector: Option<&str>) -> Result<Vec<BrowserProfile>> {
        list_profiles(browser_selector)
    }

    fn from_browser(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        Self::from_browser_with_runtime(
            &rt,
            provider,
            browser_selector,
            profile_id,
            &AccountOptions {
                is_active: true,
                ..Default::default()
            },
        )
    }

    fn from_browser_with_runtime(
        runtime: &Runtime,
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        options: &AccountOptions<'_>,
    ) -> Result<Self> {
        let cookies = extract_cookies(provider, browser_selector, profile_id)?;
        account_from_cookies_list(runtime, provider, &cookies, options)
    }

    fn from_cdp(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
        cancel_token: Option<&CancelToken>,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        let cookies = cdp_extract_cookies(&rt, provider, cdp_http_url, timeout_ms, cancel_token)?;
        account_from_cookies_list(
            &rt,
            provider,
            &cookies,
            &AccountOptions {
                is_active: true,
                ..Default::default()
            },
        )
    }

    fn from_login(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
        cancel_token: Option<&CancelToken>,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        let cookies = login_interactive(
            &rt,
            provider,
            browser_selector,
            profile_id,
            timeout_ms,
            headless,
            cancel_token,
        )?;
        account_from_cookies_list(
            &rt,
            provider,
            &cookies,
            &AccountOptions {
                is_active: true,
                ..Default::default()
            },
        )
    }

    fn from_browser_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let browser = browser_selector.map(str::to_owned);
        let profile = profile_id.map(str::to_owned);
        Box::pin(spawn_c_task(None, move || {
            Account::from_browser(provider, browser.as_deref(), profile.as_deref())
        }))
    }

    fn from_cdp_async(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
        cancel_token: Option<&CancelToken>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let url = cdp_http_url.to_owned();
        let cancel_on_drop = cancel_token
            .and_then(|p| p.child().ok())
            .or_else(|| CancelToken::new().ok());
        let worker_cancel = cancel_on_drop.clone();
        Box::pin(spawn_c_task(cancel_on_drop, move || {
            Account::from_cdp(provider, &url, timeout_ms, worker_cancel.as_ref())
        }))
    }

    fn from_login_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
        cancel_token: Option<&CancelToken>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let browser = browser_selector.map(str::to_owned);
        let profile = profile_id.map(str::to_owned);
        let cancel_on_drop = cancel_token
            .and_then(|p| p.child().ok())
            .or_else(|| CancelToken::new().ok());
        let worker_cancel = cancel_on_drop.clone();
        Box::pin(spawn_c_task(cancel_on_drop, move || {
            Account::from_login(
                provider,
                browser.as_deref(),
                profile.as_deref(),
                timeout_ms,
                headless,
                worker_cancel.as_ref(),
            )
        }))
    }
}

/// Extension constructors on [`Client`] and [`AsyncClient`] using browser-auth sources.
pub trait BrowserClientExt: Sized {
    fn from_browser(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Result<Self>;
    fn from_browser_with_options(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        options: &ClientOptions,
    ) -> Result<Self>;
    fn from_cdp(provider: ProviderType, cdp_http_url: &str, timeout_ms: u32) -> Result<Self>;
    fn from_login(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
    ) -> Result<Self>;
}

impl BrowserClientExt for Client {
    fn from_browser(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Result<Self> {
        Self::from_browser_with_options(
            provider,
            browser_selector,
            profile_id,
            &ClientOptions::default(),
        )
    }

    fn from_browser_with_options(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        options: &ClientOptions,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        let acc = Account::from_browser(provider, browser_selector, profile_id)?;
        Self::create_with_options(&rt, &acc, options)
    }

    fn from_cdp(provider: ProviderType, cdp_http_url: &str, timeout_ms: u32) -> Result<Self> {
        let rt = Runtime::shared()?;
        let acc = Account::from_cdp(provider, cdp_http_url, timeout_ms, None)?;
        Self::create(&rt, &acc)
    }

    fn from_login(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
    ) -> Result<Self> {
        let rt = Runtime::shared()?;
        let acc = Account::from_login(
            provider,
            browser_selector,
            profile_id,
            timeout_ms,
            headless,
            None,
        )?;
        Self::create(&rt, &acc)
    }
}

impl BrowserClientExt for AsyncClient {
    fn from_browser(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Result<Self> {
        Ok(Client::from_browser(provider, browser_selector, profile_id)?.into_async())
    }

    fn from_browser_with_options(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        options: &ClientOptions,
    ) -> Result<Self> {
        Ok(
            Client::from_browser_with_options(provider, browser_selector, profile_id, options)?
                .into_async(),
        )
    }

    fn from_cdp(provider: ProviderType, cdp_http_url: &str, timeout_ms: u32) -> Result<Self> {
        Ok(Client::from_cdp(provider, cdp_http_url, timeout_ms)?.into_async())
    }

    fn from_login(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
    ) -> Result<Self> {
        Ok(
            Client::from_login(provider, browser_selector, profile_id, timeout_ms, headless)?
                .into_async(),
        )
    }
}

/// Async extension constructors on [`AsyncClient`] running extraction off-thread and opening seamlessly.
pub trait BrowserAsyncClientExt: Sized {
    fn from_browser_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
    fn from_cdp_async(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
    fn from_login_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>>;
}

impl BrowserAsyncClientExt for AsyncClient {
    fn from_browser_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let browser = browser_selector.map(str::to_owned);
        let profile = profile_id.map(str::to_owned);
        Box::pin(spawn_c_task(None, move || {
            AsyncClient::from_browser(provider, browser.as_deref(), profile.as_deref())
        }))
    }

    fn from_cdp_async(
        provider: ProviderType,
        cdp_http_url: &str,
        timeout_ms: u32,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let url = cdp_http_url.to_owned();
        Box::pin(spawn_c_task(None, move || {
            AsyncClient::from_cdp(provider, &url, timeout_ms)
        }))
    }

    fn from_login_async(
        provider: ProviderType,
        browser_selector: Option<&str>,
        profile_id: Option<&str>,
        timeout_ms: u32,
        headless: bool,
    ) -> Pin<Box<dyn Future<Output = Result<Self>> + Send + 'static>> {
        let browser = browser_selector.map(str::to_owned);
        let profile = profile_id.map(str::to_owned);
        Box::pin(spawn_c_task(None, move || {
            AsyncClient::from_login(
                provider,
                browser.as_deref(),
                profile.as_deref(),
                timeout_ms,
                headless,
            )
        }))
    }
}

pub mod prelude {
    pub use crate::{BrowserAccountExt, BrowserAsyncClientExt, BrowserClientExt};
}
