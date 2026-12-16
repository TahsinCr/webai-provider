//! Credential storage abstractions (`MemoryCredentialStore`, `FileCredentialStore`).

use std::collections::BTreeMap;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use crate::error::{ErrorKind, Result, WebAIError};
use crate::models::json::{self, Value};
use crate::{sys, ProviderType};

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

/// Thread-safe in-memory credential store.
#[derive(Debug, Default)]
pub struct MemoryCredentialStore {
    entries: Mutex<BTreeMap<(String, String), StoredAccount>>,
}

impl MemoryCredentialStore {
    pub fn new() -> Self {
        Self::default()
    }
}

impl CredentialStore for MemoryCredentialStore {
    fn save(&self, account: &StoredAccount) -> Result<()> {
        let mut guard = self
            .entries
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        guard.insert(
            (account.provider.as_str().to_owned(), account.id.clone()),
            account.clone(),
        );
        Ok(())
    }

    fn load(&self, provider: ProviderType, id: &str) -> Result<Option<StoredAccount>> {
        let guard = self
            .entries
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        Ok(guard
            .get(&(provider.as_str().to_owned(), id.to_owned()))
            .cloned())
    }

    fn delete(&self, provider: ProviderType, id: &str) -> Result<bool> {
        let mut guard = self
            .entries
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        Ok(guard
            .remove(&(provider.as_str().to_owned(), id.to_owned()))
            .is_some())
    }

    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>> {
        let guard = self
            .entries
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        Ok(guard
            .values()
            .filter(|a| provider.map_or(true, |p| a.provider == p))
            .cloned()
            .collect())
    }
}

/// Atomic, `0o600`-protected JSON file credential store.
#[derive(Debug)]
pub struct FileCredentialStore {
    path: PathBuf,
    lock: Mutex<()>,
}

impl FileCredentialStore {
    pub fn new(path: impl Into<PathBuf>) -> Self {
        Self {
            path: path.into(),
            lock: Mutex::new(()),
        }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    fn read_all_locked(&self) -> Result<BTreeMap<(String, String), StoredAccount>> {
        if !self.path.exists() {
            return Ok(BTreeMap::new());
        }
        let raw = fs::read_to_string(&self.path)
            .map_err(|e| store_err(format!("Failed reading credential store: {e}")))?;
        let mut out = BTreeMap::new();
        let Some(root) = json::parse(&raw) else {
            return Err(store_err("Credential store JSON is malformed"));
        };
        let Some(arr) = root.get("accounts").and_then(Value::as_array) else {
            return Ok(out);
        };
        for item in arr {
            let Some(p_str) = item.get_str("provider") else {
                continue;
            };
            let Ok(provider) = p_str.parse::<ProviderType>() else {
                continue;
            };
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
            if !id.is_empty() {
                out.insert(
                    (provider.as_str().to_owned(), id.clone()),
                    StoredAccount {
                        provider,
                        id,
                        name,
                        cookies,
                    },
                );
            }
        }
        Ok(out)
    }

    fn write_all_locked(&self, map: &BTreeMap<(String, String), StoredAccount>) -> Result<()> {
        if let Some(parent) = self.path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)
                    .map_err(|e| store_err(format!("Failed creating credential directory: {e}")))?;
            }
        }
        let accounts: Vec<Value> = map
            .values()
            .map(|a| {
                let mut obj = BTreeMap::new();
                obj.insert(
                    "provider".to_string(),
                    Value::String(a.provider.as_str().to_owned()),
                );
                obj.insert("id".to_string(), Value::String(a.id.clone()));
                obj.insert("name".to_string(), Value::String(a.name.clone()));
                let c_map: BTreeMap<String, Value> = a
                    .cookies
                    .iter()
                    .map(|(k, v)| (k.clone(), Value::String(v.clone())))
                    .collect();
                obj.insert("cookies".to_string(), Value::Object(c_map));
                Value::Object(obj)
            })
            .collect();
        let mut root = BTreeMap::new();
        root.insert("schema_version".to_string(), Value::Number(1.0));
        root.insert("accounts".to_string(), Value::Array(accounts));
        let serialized = Value::Object(root).to_json_string();

        let tmp = self.path.with_extension("tmp");
        {
            let mut opts = fs::OpenOptions::new();
            opts.write(true).create(true).truncate(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                opts.mode(0o600);
            }
            let mut f = opts
                .open(&tmp)
                .map_err(|e| store_err(format!("Failed opening temp store file: {e}")))?;
            f.write_all(serialized.as_bytes())
                .map_err(|e| store_err(format!("Failed writing credential store: {e}")))?;
            f.sync_all()
                .map_err(|e| store_err(format!("Failed flushing credential store: {e}")))?;
        }
        fs::rename(&tmp, &self.path)
            .map_err(|e| store_err(format!("Failed committing credential store: {e}")))?;
        Ok(())
    }
}

impl CredentialStore for FileCredentialStore {
    fn save(&self, account: &StoredAccount) -> Result<()> {
        let _guard = self
            .lock
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let mut map = self.read_all_locked()?;
        map.insert(
            (account.provider.as_str().to_owned(), account.id.clone()),
            account.clone(),
        );
        self.write_all_locked(&map)
    }

    fn load(&self, provider: ProviderType, id: &str) -> Result<Option<StoredAccount>> {
        let _guard = self
            .lock
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let map = self.read_all_locked()?;
        Ok(map
            .get(&(provider.as_str().to_owned(), id.to_owned()))
            .cloned())
    }

    fn delete(&self, provider: ProviderType, id: &str) -> Result<bool> {
        let _guard = self
            .lock
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let mut map = self.read_all_locked()?;
        let removed = map
            .remove(&(provider.as_str().to_owned(), id.to_owned()))
            .is_some();
        if removed {
            self.write_all_locked(&map)?;
        }
        Ok(removed)
    }

    fn list(&self, provider: Option<ProviderType>) -> Result<Vec<StoredAccount>> {
        let _guard = self
            .lock
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        let map = self.read_all_locked()?;
        Ok(map
            .values()
            .filter(|a| provider.map_or(true, |p| a.provider == p))
            .cloned()
            .collect())
    }
}
