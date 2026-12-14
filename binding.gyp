{
  "targets": [
    {
      "target_name": "webaiprovider_native",
      "sources": [
        "bindings/nodejs/webaiprovider/wp_napi.c"
      ],
      "include_dirs": [
        "include"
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
        "<!(node -e \"const fs=require('fs'),path=require('path');const name=process.platform==='win32'?'webaiprovider.lib':'libwebaiprovider.a';const cands=[process.env.WP_CORE_LIB_DIR,path.join(process.cwd(),'build','release'),path.join(process.cwd(),'build','Release')].filter(Boolean);const found=cands.map(d=>path.resolve(d,name)).find(p=>fs.existsSync(p));if(!found){console.error('Could not find '+name);process.exit(1);}console.log(found);\")"
      ],
      "conditions": [
        ["OS=='linux'", {
          "libraries": ["-lcurl", "-llz4", "-lyyjson", "-lcrypto", "-lstdc++", "-lpthread"]
        }],
        ["OS=='mac'", {
          "xcode_settings": {
            "OTHER_CFLAGS": ["-std=c99", "-O3"]
          },
          "libraries": ["-lcurl", "-llz4", "-lyyjson", "-lcrypto", "-lc++", "-lpthread"]
        }],
        ["OS=='win'", {
          "libraries": ["libcurl.lib", "lz4.lib", "yyjson.lib", "libcrypto.lib", "ws2_32.lib"]
        }]
      ]
    }
  ]
}
