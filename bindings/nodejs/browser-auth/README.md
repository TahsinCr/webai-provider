# `@webaiprovider/browser-auth`

Optional native desktop browser profile discovery, SQLite snapshot cookie extraction (`v10`/`v11`/DPAPI), and Chrome DevTools Protocol (CDP) WebSocket cookie extraction add-on for [`webaiprovider`](https://www.npmjs.com/package/webaiprovider).

## Install

```bash
npm install webaiprovider @webaiprovider/browser-auth
```

## Quick Example

```js
const auth = require("@webaiprovider/browser-auth");
const { Account, Client, ProviderType } = require("webaiprovider");

const profiles = await auth.listProfiles("chromium");
const cookies = await auth.extractCookies(ProviderType.ChatGPT, "chromium");
const account = new Account(ProviderType.ChatGPT, { cookies });
```

See the full multi-language guides in [webaiprovider](https://github.com/TahsinCr/webai-provider).
