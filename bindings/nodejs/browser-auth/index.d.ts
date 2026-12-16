export interface BrowserProfile {
  family: string;
  browser: string;
  id: string;
  name: string;
  cookiesPath: string;
  keyFilePath: string;
}

export interface BrowserCookie {
  name: string;
  value: string;
  domain: string;
  path: string;
  expiresUnix: number;
  secure: boolean;
}

export function abiVersion(): number;
export function listProfiles(browserSelector?: string): Promise<BrowserProfile[]>;
export function extractCookies(
  provider: string | number,
  browserSelector?: string,
  profileId?: string
): Promise<BrowserCookie[]>;
export function extractCookiesFromProfile(
  provider: string | number,
  family: string,
  cookiesPath: string,
  keyFilePath?: string
): Promise<BrowserCookie[]>;
export function cdpExtractCookies(
  provider: string | number,
  cdpHttpUrl: string,
  timeoutMs?: number
): Promise<BrowserCookie[]>;

export interface LoginInteractiveOptions {
  browserSelector?: string;
  profileId?: string;
  timeoutMs?: number;
  headless?: boolean;
}

export function loginInteractive(
  provider: string | number,
  options?: LoginInteractiveOptions
): Promise<BrowserCookie[]>;
