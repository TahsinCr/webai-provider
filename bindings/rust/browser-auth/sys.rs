#![allow(non_camel_case_types)]

use std::ffi::c_void;

use webaiprovider::sys::{
    wp_account_t, wp_allocator_t, wp_cancel_token_t, wp_error_t, wp_owned_str_t,
    wp_provider_type_t, wp_runtime_t, wp_status_t, wp_str_view_t,
};

#[repr(C)]
pub struct wp_browser_profile_t {
    pub family: wp_owned_str_t,
    pub browser: wp_owned_str_t,
    pub id: wp_owned_str_t,
    pub name: wp_owned_str_t,
    pub cookies_path: wp_owned_str_t,
    pub key_file_path: wp_owned_str_t,
}

#[repr(C)]
pub struct wp_browser_profile_list_t {
    pub items: *mut wp_browser_profile_t,
    pub count: usize,
    pub alloc_ctx_: *mut c_void,
    pub free_fn_: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

#[repr(C)]
pub struct wp_browser_cookie_entry_t {
    pub name: wp_owned_str_t,
    pub value: wp_owned_str_t,
    pub domain: wp_owned_str_t,
    pub path: wp_owned_str_t,
    pub expires_unix: i64,
    pub secure: u8,
}

#[repr(C)]
pub struct wp_browser_cookie_list_t {
    pub items: *mut wp_browser_cookie_entry_t,
    pub count: usize,
    pub alloc_ctx_: *mut c_void,
    pub free_fn_: Option<unsafe extern "C" fn(*mut c_void, *mut c_void)>,
}

extern "C" {
    pub fn wp_browser_auth_abi_version() -> u32;

    pub fn wp_browser_list_profiles(
        browser_selector: wp_str_view_t,
        allocator: *const wp_allocator_t,
        out_profiles: *mut wp_browser_profile_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_extract_cookies(
        provider: wp_provider_type_t,
        browser_selector: wp_str_view_t,
        profile_id: wp_str_view_t,
        allocator: *const wp_allocator_t,
        out_cookies: *mut wp_browser_cookie_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_extract_cookies_from_profile(
        provider: wp_provider_type_t,
        family: wp_str_view_t,
        cookies_path: wp_str_view_t,
        key_file_path: wp_str_view_t,
        allocator: *const wp_allocator_t,
        out_cookies: *mut wp_browser_cookie_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_cdp_extract_cookies(
        runtime: *mut wp_runtime_t,
        provider: wp_provider_type_t,
        cdp_http_url: wp_str_view_t,
        timeout_ms: u32,
        cancel_token: *mut wp_cancel_token_t,
        allocator: *const wp_allocator_t,
        out_cookies: *mut wp_browser_cookie_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_login_interactive(
        runtime: *mut wp_runtime_t,
        provider: wp_provider_type_t,
        browser_selector: wp_str_view_t,
        profile_id: wp_str_view_t,
        timeout_ms: u32,
        headless: std::ffi::c_int,
        cancel_token: *mut wp_cancel_token_t,
        allocator: *const wp_allocator_t,
        out_cookies: *mut wp_browser_cookie_list_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_account_from_browser(
        runtime: *mut wp_runtime_t,
        provider: wp_provider_type_t,
        browser_selector: wp_str_view_t,
        profile_id: wp_str_view_t,
        allocator: *const wp_allocator_t,
        out_account: *mut *mut wp_account_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_account_from_cdp(
        runtime: *mut wp_runtime_t,
        provider: wp_provider_type_t,
        cdp_http_url: wp_str_view_t,
        timeout_ms: u32,
        cancel_token: *mut wp_cancel_token_t,
        allocator: *const wp_allocator_t,
        out_account: *mut *mut wp_account_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_account_from_login(
        runtime: *mut wp_runtime_t,
        provider: wp_provider_type_t,
        browser_selector: wp_str_view_t,
        profile_id: wp_str_view_t,
        timeout_ms: u32,
        headless: std::ffi::c_int,
        cancel_token: *mut wp_cancel_token_t,
        allocator: *const wp_allocator_t,
        out_account: *mut *mut wp_account_t,
        err: *mut wp_error_t,
    ) -> wp_status_t;

    pub fn wp_browser_profile_list_free(list: *mut wp_browser_profile_list_t);
    pub fn wp_browser_cookie_list_free(list: *mut wp_browser_cookie_list_t);
}
