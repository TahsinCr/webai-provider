#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

#include "json/json.hpp"
#include "sentinel/sentinel_vm.hpp"
#include "webaiprovider/webaiprovider.hpp"

namespace {

using namespace wp::core::sentinel;

std::string encode_vm_program(std::string_view program_json, std::string_view key) {
    auto xored = xor_utf32_strings(program_json, key);
    assert(xored.has_value());
    auto encoded = btoa_latin1(*xored);
    assert(encoded.has_value());
    return *encoded;
}

void test_spec_and_sdk_adaptation() {
    const SentinelSpec &def = SentinelSpec::default_spec();
    assert(def.initial_prefix == "gAAAAAC");
    assert(def.enforcement_prefix == "gAAAAAB");
    assert(def.proof_suffix == "~S");
    assert(def.nonce_index == 3);
    assert(def.elapsed_index == 9);
    assert(def.vm_opcodes.at("resolve") == 3);

    const char *custom_js = R"js(
        var requirementsTokenPrefix = "gReq";
        var enforcementTokenPrefix = "gEnf";
        function getRequirementsToken(x) { return p + "~X"; }
        var maxAttempts = 250000;
        function _runCheck() { ctx[4] = nonce, ctx[11] = elapsed; }
        ["ai", "customProbe", "solana"].map(k => Number(k in window));
        // sentinel/20269999abcd/sdk.js
        m.set(31, (a) => { step = 0, cb(btoa(a)); });
    )js";
    wp_error_t err{};
    wp_error_init(&err);
    auto adapted = SentinelSpec::from_sdk_source(custom_js, {}, {}, &err);
    wp_error_reset(&err);
    assert(adapted.has_value());
    assert(adapted->sdk_version == "20269999abcd");
    assert(adapted->initial_prefix == "gReq");
    assert(adapted->enforcement_prefix == "gEnf");
    assert(adapted->proof_suffix == "~X");
    assert(adapted->max_attempts == 250000);
    assert(adapted->nonce_index == 4);
    assert(adapted->elapsed_index == 11);
    assert(adapted->window_probe_keys.size() == 3);
    assert(adapted->window_probe_keys[1] == "customProbe");
}

void test_pow_and_runtime_enforcement() {
    SentinelRuntime rt("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36");
    wp_error_t err{};
    wp_error_init(&err);
    auto initial = rt.create_initial_proof(&err);
    assert(initial.has_value());
    assert(initial->starts_with("gAAAAAC"));
    assert(initial->ends_with("~S"));

    // Simulate a Turnstile VM program using opcodes 2 (load_imm), 6 (getprop), 20 (branch_eq), 3 (resolve)
    const char *dx_prog = R"json([
        [2, 100, "navigator"],
        [6, 101, 10, 100],
        [2, 102, "platform"],
        [6, 103, 101, 102],
        [30, 105, 106, [], [[2, 106, "ok"], [3, "turnstile-ok"]]],
        [2, 104, "Linux x86_64"],
        [20, 103, 104, 105]
    ])json";
    std::string dx_b64 = encode_vm_program(dx_prog, *initial);

    std::string req_json = std::string(R"({"prepare_token":"prep-tok-1","proofofwork":{"required":true,"seed":"0.5","difficulty":"0"},"turnstile":{"required":true,"dx":")") +
                           dx_b64 + R"("}})";
    auto bundle = rt.solve_challenge(req_json, {}, *initial, &err);
    if (!bundle.has_value()) {
        std::cerr << "solve_challenge err: " << (err.message ? err.message : "none") << "\n";
    }
    wp_error_reset(&err);
    assert(bundle.has_value());
    assert(bundle->prepare_token == "prep-tok-1");
    assert(bundle->proof_token.starts_with("gAAAAAB"));
    assert(bundle->proof_token.ends_with("~S"));
    assert(bundle->turnstile_token.has_value());

    auto decoded_ts = atob_latin1(*bundle->turnstile_token);
    assert(decoded_ts.has_value() && *decoded_ts == "turnstile-ok");

    // Verify unsafe nested-quantifier regex is rejected safely inside VM
    const char *unsafe_dx = R"json([
        [2, 100, "(a+)+$"],
        [11, 101, 100],
        [3, "should-not-run"]
    ])json";
    std::string unsafe_b64 = encode_vm_program(unsafe_dx, *initial);
    auto win = build_virtual_window(rt.user_agent(), SentinelSpec::default_spec(), 1000.0, 0);
    SentinelVM vm(win);
    wp_error_t vm_err{};
    wp_error_init(&vm_err);
    auto bad_res = vm.execute(unsafe_b64, *initial, false, &vm_err);
    assert(!bad_res.has_value());
    assert(vm_err.status == WP_ERR_COMPATIBILITY);
    wp_error_reset(&vm_err);
    win->entries.clear();
}

void test_c_abi_sentinel_runtime() {
    auto srt = wp::SentinelRuntime::create().value();
    auto tok = srt.build_requirement_token("free", "chatgpt-send", "Mozilla/5.0").value();
    assert(tok.starts_with("gAAAAAC"));

    auto bundle_json = srt.solve_challenge(
                              R"({"prepare_token":"prep-c","proofofwork":{"required":false},"turnstile":{"required":false}})",
                              "Mozilla/5.0",
                              tok
    )
                           .value();
    assert(bundle_json.find("prep-c") != std::string::npos);
    assert(bundle_json.find("openai-sentinel-proof-token") != std::string::npos);
    assert(srt.clear().has_value());
}

void test_float_xor_live_reg_map_and_try_json_parse() {
    SentinelRuntime rt("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36");
    wp_error_t err{};
    wp_error_init(&err);
    auto win = build_virtual_window(rt.user_agent(), SentinelSpec::default_spec(), 1000.0, 0);
    SentinelVM vm(win);

    // Verify:
    // - load_reg_map (12) exposes live register map by numeric key
    // - json_parse (14) inside try_call_raw (13) catches invalid JSON without fatal error
    // - float immediate 0.23 formats as "0.23" (not "0.23000000000000001") in xor (1)
    const char *prog = R"json([
        [2, 100, "{\"ok\":\"yes\"}"],
        [12, 101],
        [2, 120, 100],
        [6, 102, 101, 120],
        [2, 103, "not-json"],
        [13, 104, 14, 105, 103],
        [2, 106, 0.23],
        [1, 102, 106],
        [1, 102, 106],
        [14, 107, 102],
        [2, 108, "ok"],
        [6, 109, 107, 108],
        [3, "yes"]
    ])json";
    std::string b64 = encode_vm_program(prog, "test-key-1");
    auto res = vm.execute(b64, "test-key-1", false, &err);
    if (!res.has_value()) {
        std::cerr << "vm err: " << (err.message ? err.message : "none") << "\n";
    }
    wp_error_reset(&err);
    assert(res.has_value());
    auto decoded = atob_latin1(*res);
    assert(decoded.has_value() && *decoded == "yes");

    // Also confirm 0.23 directly xored with "0.23" matches VM result
    const char *xor_prog = R"json([
        [2, 100, "{\"v\":1}"],
        [2, 101, 0.23],
        [1, 100, 101],
        [2, 102, "0.23"],
        [1, 100, 102],
        [14, 103, 100],
        [3, "roundtrip-ok"]
    ])json";
    auto res2 = vm.execute(encode_vm_program(xor_prog, "test-key-2"), "test-key-2", false, &err);
    wp_error_reset(&err);
    assert(res2.has_value());
    auto decoded2 = atob_latin1(*res2);
    assert(decoded2.has_value() && *decoded2 == "roundtrip-ok");

    win->entries.clear();
}

}  // namespace

int main() {
    test_spec_and_sdk_adaptation();
    test_pow_and_runtime_enforcement();
    test_c_abi_sentinel_runtime();
    test_float_xor_live_reg_map_and_try_json_parse();
    std::cout << "All Sentinel VM & Runtime tests passed." << std::endl;
    return 0;
}
