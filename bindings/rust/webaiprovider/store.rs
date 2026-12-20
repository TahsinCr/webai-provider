//! Credential storage abstractions backed by the C99 `wp_store_*` atomic store API.

use std::collections::BTreeMap;
use std::mem::MaybeUninit;
use std::path::{Path, PathBuf};
use std::ptr::null_mut;
use std::sync::{Arc, Mutex};

use crate::error::{owned_str_to_string, str_view, ErrorGuard, ErrorKind, Result, WebAIError};
use crate::models::json::{self, Value};
use crate::{sys, ProviderType, Runtime};

/// Persisted account credentials (provider + account ID + cookies).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StoredAccount {
    pub provider: ProviderType,
    pub id: String,
    pub name: String,
    pub cookies: BTreeMap<String, String>,
}

/// Uniform credential storage interface mirroring Python's `CredentialStore`.
pub trait CredentialStore: Send + Sync {
    fn save(&self, account: &StoredAccount) -> Result<()>;
    fn load(&self, provider: ProviderType, id: &str) -> Result<Option<StoredAccount>>;
    fn delete(&self, provider: ProviderType, id: &str) -> Result<bool>;
    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>>;
}

fn store_err(msg: impl Into<String>) -> WebAIError {
    WebAIError {
        status: sys::WP_ERR_PROVIDER,
        kind: ErrorKind::Provider,
        code: "credential_store_error".to_string(),
        provider: String::new(),
        http_status: 0,
        retry_after_ms: None,
        message_submitted: None,
        capability: 0,
        fatal: true,
        message: msg.into(),
    }
}

fn account_key(provider: ProviderType, id: &str) -> String {
    format!("{}:{id}", provider.as_str())
}

fn encode_account(account: &StoredAccount) -> String {
    let mut obj = BTreeMap::new();
    obj.insert(
        "provider".to_string(),
        Value::String(account.provider.as_str().to_owned()),
    );
    obj.insert("id".to_string(), Value::String(account.id.clone()));
    obj.insert("name".to_string(), Value::String(account.name.clone()));
    let c_map: BTreeMap<String, Value> = account
        .cookies
        .iter()
        .map(|(k, v)| (k.clone(), Value::String(v.clone())))
        .collect();
    obj.insert("cookies".to_string(), Value::Object(c_map));
    Value::Object(obj).to_json_string()
}

fn decode_account(raw: &str) -> Result<StoredAccount> {
    let item = json::parse(raw).ok_or_else(|| store_err("Credential store JSON is malformed"))?;
    let p_str = item
        .get_str("provider")
        .ok_or_else(|| store_err("Credential store entry missing provider"))?;
    let provider = p_str
        .parse::<ProviderType>()
        .map_err(|_| store_err(format!("Unknown provider in credential store: {p_str}")))?;
    let id = item.get_str("id").unwrap_or("").to_owned();
    let name = item.get_str("name").unwrap_or("").to_owned();
    let mut cookies = BTreeMap::new();
    if let Some(obj) = item.get("cookies").and_then(Value::as_object) {
        for (k, v) in obj {
            if let Some(s) = v.as_str() {
                cookies.insert(k.clone(), s.to_owned());
            }
        }
    }
    Ok(StoredAccount {
        provider,
        id,
        name,
        cookies,
    })
}

struct NativeStoreInner {
    raw: *mut sys::wp_store_t,
    _runtime: Runtime,
}

unsafe impl Send for NativeStoreInner {}
unsafe impl Sync for NativeStoreInner {}

impl Drop for NativeStoreInner {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { sys::wp_store_destroy(self.raw) };
            self.raw = null_mut();
        }
    }
}

impl std::fmt::Debug for NativeStoreInner {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("NativeStoreInner").finish_non_exhaustive()
    }
}

#[derive(Debug, Clone)]
struct NativeStore(Arc<NativeStoreInner>);

impl NativeStore {
    fn memory() -> Result<Self> {
        let rt = Runtime::shared()?;
        let mut h: *mut sys::wp_store_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_store_create_memory(rt.raw(), &mut h, err.as_mut_ptr()) };
        if rc != sys::WP_OK || h.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self(Arc::new(NativeStoreInner {
            raw: h,
            _runtime: rt,
        })))
    }

    fn file(path: &Path) -> Result<Self> {
        let rt = Runtime::shared()?;
        let p = path
            .to_str()
            .ok_or_else(|| store_err("Credential store path is not valid UTF-8"))?;
        let mut h: *mut sys::wp_store_t = null_mut();
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_store_create_file(rt.raw(), str_view(p), &mut h, err.as_mut_ptr()) };
        if rc != sys::WP_OK || h.is_null() {
            return Err(err.into_error(rc));
        }
        Ok(Self(Arc::new(NativeStoreInner {
            raw: h,
            _runtime: rt,
        })))
    }

    fn save(&self, account: &StoredAccount) -> Result<()> {
        let key = account_key(account.provider, &account.id);
        let payload = encode_account(account);
        let mut err = ErrorGuard::new();
        let rc = unsafe {
            sys::wp_store_save(
                self.0.raw,
                str_view(&key),
                str_view(&payload),
                err.as_mut_ptr(),
            )
        };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    fn load_key(&self, key: &str) -> Result<Option<StoredAccount>> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc =
            unsafe { sys::wp_store_load(self.0.raw, str_view(key), &mut out, err.as_mut_ptr()) };
        if rc == sys::WP_ERR_REMOTE_NOT_FOUND {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Ok(None);
        }
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw = owned_str_to_string(out);
        decode_account(&raw).map(Some)
    }

    fn delete_key(&self, key: &str) -> Result<()> {
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_store_delete(self.0.raw, str_view(key), err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            return Err(err.into_error(rc));
        }
        Ok(())
    }

    fn list_keys(&self) -> Result<Vec<String>> {
        let mut out = unsafe { MaybeUninit::<sys::wp_owned_str_t>::zeroed().assume_init() };
        let mut err = ErrorGuard::new();
        let rc = unsafe { sys::wp_store_list_keys(self.0.raw, &mut out, err.as_mut_ptr()) };
        if rc != sys::WP_OK {
            unsafe { sys::wp_owned_str_free(&mut out) };
            return Err(err.into_error(rc));
        }
        let raw = owned_str_to_string(out);
        let Some(arr) = json::parse(&raw).and_then(|v| v.as_array().map(|s| s.to_vec())) else {
            return Ok(Vec::new());
        };
        Ok(arr
            .into_iter()
            .filter_map(|v| v.as_str().map(str::to_owned))
            .collect())
    }

    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>> {
        let prefix = provider.map(|p| format!("{}:", p.as_str()));
        let mut out = Vec::new();
        for key in self.list_keys()? {
            if let Some(ref pfx) = prefix {
                if !key.starts_with(pfx) {
                    continue;
                }
            }
            if let Some(acc) = self.load_key(&key)? {
                if provider.is_none_or(|p| acc.provider == p) {
                    out.push(acc);
                }
            }
        }
        Ok(out)
    }
}

/// Thread-safe in-memory credential store backed by C99 `wp_store_create_memory`.
#[derive(Debug, Default)]
pub struct MemoryCredentialStore {
    inner: Mutex<Option<NativeStore>>,
}

impl MemoryCredentialStore {
    pub fn new() -> Self {
        Self::default()
    }

    fn ensure(&self) -> Result<NativeStore> {
        let mut guard = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(store) = guard.as_ref() {
            return Ok(store.clone());
        }
        let created = NativeStore::memory()?;
        *guard = Some(created.clone());
        Ok(created)
    }
}

impl CredentialStore for MemoryCredentialStore {
    fn save(&self, account: &StoredAccount) -> Result<()> {
        self.ensure()?.save(account)
    }

    fn load(&self, provider: ProviderType, id: &str) -> Result<Option<StoredAccount>> {
        let key = account_key(provider, id);
        self.ensure()?.load_key(&key)
    }

    fn delete(&self, provider: ProviderType, id: &str) -> Result<bool> {
        let store = self.ensure()?;
        let key = account_key(provider, id);
        let existed = store.load_key(&key)?.is_some();
        if existed {
            store.delete_key(&key)?;
        }
        Ok(existed)
    }

    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>> {
        self.ensure()?.list(provider)
    }
}

/// Atomic, `0o600`-protected, symlink-safe credential store backed by C99 `wp_store_create_file`.
#[derive(Debug)]
pub struct FileCredentialStore {
    path: PathBuf,
    inner: Mutex<Option<NativeStore>>,
}

impl FileCredentialStore {
    pub fn new(path: impl Into<PathBuf>) -> Self {
        Self {
            path: path.into(),
            inner: Mutex::new(None),
        }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    fn ensure(&self) -> Result<NativeStore> {
        let mut guard = self.inner.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(store) = guard.as_ref() {
            return Ok(store.clone());
        }
        let created = NativeStore::file(&self.path)?;
        *guard = Some(created.clone());
        Ok(created)
    }
}

impl CredentialStore for FileCredentialStore {
    fn save(&self, account: &StoredAccount) -> Result<()> {
        self.ensure()?.save(account)
    }

    fn load(&self, provider: ProviderType, id: &str) -> Result<Option<StoredAccount>> {
        let key = account_key(provider, id);
        self.ensure()?.load_key(&key)
    }

    fn delete(&self, provider: ProviderType, id: &str) -> Result<bool> {
        let store = self.ensure()?;
        let key = account_key(provider, id);
        let existed = store.load_key(&key)?.is_some();
        if existed {
            store.delete_key(&key)?;
        }
        Ok(existed)
    }

    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>> {
        self.ensure()?.list(provider)
    }
}
