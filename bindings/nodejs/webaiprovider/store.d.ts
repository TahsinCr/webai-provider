export interface StoredAccount {
  provider: string;
  id: string;
  name?: string;
  cookies: Record<string, string>;
}

export interface CredentialStore {
  save(account: StoredAccount): Promise<void>;
  load(provider: string, id: string): Promise<StoredAccount | null>;
  delete(provider: string, id: string): Promise<boolean>;
  list(provider?: string): Promise<StoredAccount[]>;
}

export class MemoryCredentialStore implements CredentialStore {
  constructor();
  save(account: StoredAccount): Promise<void>;
  load(provider: string, id: string): Promise<StoredAccount | null>;
  delete(provider: string, id: string): Promise<boolean>;
  list(provider?: string): Promise<StoredAccount[]>;
}

export class FileCredentialStore implements CredentialStore {
  readonly path: string;
  constructor(filePath: string);
  save(account: StoredAccount): Promise<void>;
  load(provider: string, id: string): Promise<StoredAccount | null>;
  delete(provider: string, id: string): Promise<boolean>;
  list(provider?: string): Promise<StoredAccount[]>;
}
