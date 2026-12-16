{
  "targets": [
    {
      "target_name": "webaiprovider_browser_auth_native",
      "sources": [
        "wp_napi.c"
      ],
      "include_dirs": [
        "<!(node -e \"const fs=require('fs'),path=require('path');if(fs.existsSync('../../../include/webaiprovider/abi.h')){console.log('../../../include');}else{console.log(path.join(path.dirname(require.resolve('webai-provider/package.json')),'include'));}\")",
        "<!@(node -e \"console.log((process.env.WP_EXTRA_INCLUDE_DIRS||'').split(process.platform==='win32'?';':':').filter(Boolean).join('\\n'))\")"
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
        "<!(node -e \"const fs=require('fs'),path=require('path');const name=process.platform==='win32'?'webaiprovider_browser_auth.lib':'libwebaiprovider_browser_auth.a';const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'..','..','..','build','release','Release'),path.resolve(__dirname,'..','..','..','build','Release'),path.resolve(__dirname,'build','cmake_core')].filter(Boolean);const found=cands.map(d=>path.resolve(d,name)).find(p=>fs.existsSync(p));if(!found){console.error('Could not find '+name);process.exit(1);}console.log(found);\")",
        "<!(node -e \"const fs=require('fs'),path=require('path');const name=process.platform==='win32'?'webaiprovider.lib':'libwebaiprovider.a';const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'..','..','..','build','release','Release'),path.resolve(__dirname,'..','..','..','build','Release'),path.resolve(__dirname,'build','cmake_core')].filter(Boolean);const found=cands.map(d=>path.resolve(d,name)).find(p=>fs.existsSync(p));if(!found){console.error('Could not find '+name);process.exit(1);}console.log(found);\")"
      ],
      "conditions": [
        ["OS=='linux'", {
          "libraries": [
            "<!@(node -e \"console.log((process.env.WP_EXTRA_LIB_DIRS||'').split(':').filter(Boolean).map(d=>'-L'+d).join('\\n'))\")",
            "-lsqlite3",
            "-lcurl",
            "-llz4",
            "<!(node -e \"const fs=require('fs'),path=require('path');const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'build','cmake_core')].filter(Boolean);const found=cands.map(d=>path.resolve(d,'_deps','yyjson-build','libyyjson.a')).find(p=>fs.existsSync(p));console.log(found||'-lyyjson');\")",
            "-lcrypto",
            "-ldl",
            "-lstdc++",
            "-lpthread"
          ]
        }],
        ["OS=='mac'", {
          "xcode_settings": {
            "OTHER_CFLAGS": ["-std=c99", "-O3"],
            "OTHER_LDFLAGS": ["-framework Security"],
            "MACOSX_DEPLOYMENT_TARGET": "15.0"
          },
          "libraries": [
            "<!@(node -e \"console.log((process.env.WP_EXTRA_LIB_DIRS||'').split(':').filter(Boolean).map(d=>'-L'+d).join('\\n'))\")",
            "-lsqlite3",
            "-lcurl",
            "<!(node -e \"const fs=require('fs'),path=require('path');const dirs=(process.env.WP_EXTRA_LIB_DIRS||'').split(':').filter(Boolean);const a=dirs.map(d=>path.join(d,'liblz4.a')).find(p=>fs.existsSync(p));console.log(a||'-llz4');\")",
            "<!(node -e \"const fs=require('fs'),path=require('path');const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'build','cmake_core')].filter(Boolean);const found=cands.map(d=>path.resolve(d,'_deps','yyjson-build','libyyjson.a')).find(p=>fs.existsSync(p));console.log(found||'-lyyjson');\")",
            "<!(node -e \"const fs=require('fs'),path=require('path');const dirs=(process.env.WP_EXTRA_LIB_DIRS||'').split(':').filter(Boolean);const a=dirs.map(d=>path.join(d,'libcrypto.a')).find(p=>fs.existsSync(p));console.log(a||'-lcrypto');\")",
            "-lc++",
            "-lpthread"
          ]
        }],
        ["OS=='win'", {
          "defines": ["CURL_STATICLIB"],
          "libraries": [
            "<!(node -e \"const fs=require('fs'),path=require('path');const cands=[process.env.WP_CORE_LIB_DIR,path.resolve(__dirname,'..','..','..','build','release'),path.resolve(__dirname,'build','cmake_core')].filter(Boolean);const found=cands.flatMap(d=>[path.resolve(d,'_deps','yyjson-build','Release','yyjson.lib'),path.resolve(d,'_deps','yyjson-build','yyjson.lib'),path.resolve(d,'Release','yyjson.lib'),path.resolve(d,'yyjson.lib')]).find(p=>fs.existsSync(p));console.log(found||'yyjson.lib');\")",
            "<!@(node -e \"const fs=require('fs'),path=require('path');const dirs=(process.env.WP_EXTRA_LIB_DIRS||'').split(';').filter(Boolean);if(process.env.VCPKG_INSTALLATION_ROOT)dirs.push(path.join(process.env.VCPKG_INSTALLATION_ROOT,'installed',process.env.VCPKG_TARGET_TRIPLET||'x64-windows-static-md','lib'));for(const l of ['sqlite3.lib','libcurl.lib','lz4.lib','libcrypto.lib']){const f=dirs.map(d=>path.join(d,l)).find(p=>fs.existsSync(p));console.log((f||l).replace(/\\\\/g,'/'));}for(const opt of ['libssl.lib','libzs.lib','zlib.lib','zstd.lib','nghttp2.lib','brotlidec.lib','brotlicommon.lib']){const f=dirs.map(d=>path.join(d,opt)).find(p=>fs.existsSync(p));if(f)console.log(f.replace(/\\\\/g,'/'));}\")",
            "ws2_32.lib",
            "wldap32.lib",
            "crypt32.lib",
            "secur32.lib",
            "advapi32.lib",
            "user32.lib",
            "normaliz.lib",
            "iphlpapi.lib",
            "bcrypt.lib"
          ]
        }]
      ],
      "configurations": {
        "Release": {
          "conditions": [
            ["OS=='win'", {
              "msvs_settings": {
                "VCCLCompilerTool": {
                  "RuntimeLibrary": 2
                }
              }
            }]
          ]
        },
        "Debug": {
          "conditions": [
            ["OS=='win'", {
              "msvs_settings": {
                "VCCLCompilerTool": {
                  "RuntimeLibrary": 3
                }
              }
            }]
          ]
        }
      }
    }
  ]
}
