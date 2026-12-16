# `@webai-provider/browser-auth`

Optional native desktop browser profile discovery, SQLite snapshot cookie extraction (`v10`/`v11`/DPAPI), and Chrome DevTools Protocol (CDP) WebSocket cookie extraction add-on for [`webai-provider`](https://www.npmjs.com/package/webai-provider).

## Install

```bash
npm install webai-provider @webai-provider/browser-auth
```

## Quick Example

```js
const auth = require("@webai-provider/browser-auth");
const { Account, Client, ProviderType } = require("webai-provider");

const profiles = await auth.listProfiles("chromium");
const cookies = await auth.extractCookies(ProviderType.ChatGPT, "chromium");
const account = new Account(ProviderType.ChatGPT, { cookies });
```

See the full multi-language guides in [webai-provider](https://github.com/TahsinCr/webai-provider).
