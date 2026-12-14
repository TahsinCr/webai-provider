{
  "targets": [
    {
      "target_name": "webaiprovider_browser_auth_native",
      "sources": [
        "wp_napi.c"
      ],
      "include_dirs": [
        "<!(node -e \"const fs=require('fs'),path=require('path');console.log(fs.existsSync('../../../include/webaiprovider/abi.h')?'../../../include':path.resolve(path.dirname(require.resolve('webaiprovider')),'../../../include'))\")"
      ],
      "defines": [
        "NAPI_VERSION=8",
        "WP_STATIC=1"
      ],
      "cflags": [
        "-std=c99",
        "-O3",
        "-Wall",
        "-Wextra",
        "-fvisibility=hidden"
      ],
      "libraries": [
        "<!(node -e \"const fs=require('fs'),path=require('path');const name=process.platform==='win32'?'webaiprovider_browser_auth.lib':'libwebaiprovider_browser_auth.a';const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'..','..','..','build','Release')].filter(Boolean);const found=cands.map(d=>path.resolve(d,name)).find(p=>fs.existsSync(p));if(!found){console.error('Could not find '+name);process.exit(1);}console.log(found);\")",
        "<!(node -e \"const fs=require('fs'),path=require('path');const name=process.platform==='win32'?'webaiprovider.lib':'libwebaiprovider.a';const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'..','..','..','build','Release')].filter(Boolean);const found=cands.map(d=>path.resolve(d,name)).find(p=>fs.existsSync(p));if(!found){console.error('Could not find '+name);process.exit(1);}console.log(found);\")"
      ],
      "conditions": [
        ["OS=='linux'", {
          "libraries": ["-lsqlite3", "-lcurl", "-llz4", "-lyyjson", "-lcrypto", "-ldl", "-lstdc++", "-lpthread"]
        }],
        ["OS=='mac'", {
          "xcode_settings": {
            "OTHER_CFLAGS": ["-std=c99", "-O3"],
            "OTHER_LDFLAGS": ["-framework Security"]
          },
          "libraries": ["-lsqlite3", "-lcurl", "-llz4", "-lyyjson", "-lcrypto", "-lc++", "-lpthread"]
        }],
        ["OS=='win'", {
          "libraries": ["sqlite3.lib", "crypt32.lib", "libcurl.lib", "lz4.lib", "yyjson.lib", "libcrypto.lib", "ws2_32.lib"]
        }]
      ]
    }
  ]
}
