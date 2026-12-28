// SPDX-License-Identifier: BSD-2-Clause-Patent
// Weak/hidden fallback definitions for symbols not provided by the iPadOS 27
// OPD2515 Wave 4+5 archive (macOS-only XNU UFS / FB-perf / BootGuard / crash dump).
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wmissing-prototypes"
#pragma clang diagnostic ignored "-Wmissing-variable-declarations"

#define OPD_FALLBACK __attribute__((weak, visibility("hidden")))

// Optional ArmCpu sleep/idle controls
OPD_FALLBACK int armcpu_psci_idle_control(int set, int value) { return -1; }
OPD_FALLBACK volatile uint32_t armcpu_sleep_deep[8];
OPD_FALLBACK int armcpu_sleep_psci_control(int set, uint32_t value) { return -1; }

// Optional BootLatencyTrace hooks
OPD_FALLBACK void boot_latency_fault_drain(void) {}
OPD_FALLBACK void boot_latency_pmu(int pid, uint64_t tid, uint64_t abs_t, uint32_t cpu, uint32_t switches, uint32_t status, const uint32_t counts[2]) {}
OPD_FALLBACK void boot_latency_record(uint32_t kind, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f) {}
OPD_FALLBACK void boot_latency_sb_target(uint64_t tid) {}
OPD_FALLBACK uint32_t boot_latency_snapshot(void *out, uint32_t bytes) { return 0; }
OPD_FALLBACK void boot_latency_start(void) {}
OPD_FALLBACK int boot_latency_enabled(void) { return 0; }
OPD_FALLBACK void boot_latency_waiter(int pid, uint64_t tid, unsigned state, uint64_t wait, unsigned switches, int peer, unsigned peer_code, unsigned error, const uint64_t frames[12], const uint64_t kernel[12]) {}

// Optional 4K code-signing cache telemetry (multi-line weak_import in BootLog.c)
OPD_FALLBACK uint64_t cs_native4k_chunk_ticks;
OPD_FALLBACK uint64_t cs_native4k_digest_bytes[2];
OPD_FALLBACK uint64_t cs_native4k_digest_cpu[2];
OPD_FALLBACK uint64_t cs_native4k_digest_wall[2];
OPD_FALLBACK uint64_t cs_native4k_record_ticks;

// Optional boot-payload-release hook in NativeRamBlock
OPD_FALLBACK bool ml_static_mfree_prepare(uintptr_t addr, size_t size) { return false; }

// Optional Adreno/GPU trace & DCVS telemetry
struct bo_trace;
OPD_FALLBACK void (*native_adreno_bo_hook)(const struct bo_trace *);
OPD_FALLBACK volatile uint64_t (*native_adreno_tl)[8];
OPD_FALLBACK volatile uint32_t native_adreno_tl_cap;
OPD_FALLBACK volatile uint32_t native_gpu_dcvs_extra[8];
OPD_FALLBACK volatile uint32_t native_gpu_ifpc[12];
OPD_FALLBACK volatile uint32_t native_gpu_llcc[16];
OPD_FALLBACK uint64_t native_gpu_role_thread(uint32_t pid, uint32_t role) { return 0; }
OPD_FALLBACK int native_gpu_trace_enabled(void) { return 0; }
OPD_FALLBACK void native_gpu_trace_record(uint32_t event, uint32_t pid, const uint64_t *values, uint32_t count) {}
OPD_FALLBACK uint32_t native_gpu_trace_snapshot(void *out, uint32_t bytes) { return 0; }

// Optional SoftwareAES / FairPlay / VMM-hide counters
// (native_aes_nonce_key_uses, native_aes_registered, native_aes_unsupported_key
//  are provided by NativeAES.cpp in Wave 4+5.)
OPD_FALLBACK volatile uint32_t native_aes_fairplay_key_uses;
OPD_FALLBACK volatile uint32_t native_aes_last_unsupported_selector;
OPD_FALLBACK volatile uint32_t native_vmm_hide_hits;

// Optional backlight / panel / display standby hooks
OPD_FALLBACK volatile uint32_t native_backlight_bl_en[6];
OPD_FALLBACK int sheng_display_standby_control(int set, int value) { return -1; }
OPD_FALLBACK int sheng_display_standby_diag_row(unsigned idx, char *buf, size_t cap) { return -1; }
OPD_FALLBACK int sheng_panel_power_control(int set, int value) { return -1; }
OPD_FALLBACK int sheng_panel_power_stats(uint32_t out[8]) { return -1; }

// Optional CPUFreq / idle / PMU hooks
struct cpufreq_rec;
OPD_FALLBACK volatile uint32_t native_cpufreq_count;
OPD_FALLBACK struct cpufreq_rec *native_cpufreq_ring;
OPD_FALLBACK int sheng_cpufreq_bright_save_control(int set, int value) { return -1; }
OPD_FALLBACK size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t cap) { return 0; }
OPD_FALLBACK int sheng_cpufreq_panel_off_park_control(int set, int value) { return -1; }
OPD_FALLBACK size_t sheng_cpufreq_snapshot_text(char *out, size_t cap) { return 0; }
OPD_FALLBACK volatile uint32_t sheng_idle_disallowed[8];
OPD_FALLBACK volatile uint32_t sheng_idle_enter[8];
OPD_FALLBACK bool (*sheng_pmu_fixup)(void *);

// Optional touch hooks
struct touch_trace_row;
OPD_FALLBACK volatile int native_touch_error;
OPD_FALLBACK volatile uint32_t native_touch_frames;
OPD_FALLBACK volatile uint32_t native_touch_stage_done;
OPD_FALLBACK volatile uint32_t native_touch_wake_diag[6];
OPD_FALLBACK const struct touch_trace_row *sheng_touch_trace_freeze(uint32_t *count) { return 0; }

// Optional Wi-Fi / AWDL / power policy / keyboard / LED / battery hooks
OPD_FALLBACK volatile uint32_t native_wifi_aspm[6];
OPD_FALLBACK int nw_awdl_diag_rxcfg(int set, int value) { return -1; }
OPD_FALLBACK int sheng_wifi_aspm_control(int set, int value) { return -1; }
OPD_FALLBACK volatile uint32_t sheng_wifi_sleep_off_enabled;
OPD_FALLBACK volatile uint32_t sheng_wifi_sleep_stats[6];
OPD_FALLBACK void sheng_battery_charge_limit_refresh(void) {}
OPD_FALLBACK volatile uint32_t sheng_charge_limit_pct;
OPD_FALLBACK void sheng_kb_backlight_apply(uint32_t level) {}
OPD_FALLBACK volatile uint32_t sheng_kb_backlight_level;
OPD_FALLBACK volatile uint32_t sheng_led_mode;
OPD_FALLBACK void sheng_led_refresh(void) {}
OPD_FALLBACK volatile uint32_t sheng_pm_settings_mask;
OPD_FALLBACK volatile uint32_t sheng_power_mode;
OPD_FALLBACK void sheng_power_policy_set_mode(uint32_t mode, int from_userspace) {}
OPD_FALLBACK volatile int32_t sheng_power_policy_stats[4];
OPD_FALLBACK volatile uint32_t sheng_system_sleeping;

// Passive read-only BootGuard stubs (iPadOS 27 dual-boot uses static p17 slots,
// never writes PMK8550 SDAM or triggers canary auto-reboots).
OPD_FALLBACK void opd2515_boot_guard_init(void) {}
OPD_FALLBACK void opd2515_boot_guard_format_status(char *buf, size_t cap) {
    if (buf && cap) {
        static const char kMsg[] = "state=passive slot=ipados27 confirmed=1";
        size_t n = sizeof(kMsg) - 1;
        if (n >= cap) n = cap - 1;
        for (size_t i = 0; i < n; ++i) buf[i] = kMsg[i];
        buf[n] = '\0';
    }
}
OPD_FALLBACK const char *opd2515_boot_guard_slot_name(void) { return "ipados27"; }
OPD_FALLBACK int opd2515_boot_guard_is_confirmed(void) { return 1; }
OPD_FALLBACK int opd2515_boot_guard_ctl(int op) { return 0; }

// macOS-only crash exporter & XNU-resident UFS / FB-perf hooks (iPadOS 27 uses
// drivers/ShengUfs + NativeLegacyDisplay instead of bsd/dev/sm8845_ufs.c).
OPD_FALLBACK int opd2515_dump_ws_crash(int force) { return -1; }
OPD_FALLBACK volatile uint64_t opd2515_ufs_iokit_reads;
OPD_FALLBACK volatile uint64_t opd2515_ufs_iokit_bytes;
OPD_FALLBACK volatile uint32_t opd2515_ufs_iokit_read_errors;
OPD_FALLBACK void sm8845_ufs_dump_diag(void) {}
OPD_FALLBACK void sm8845_ufs_run_bench(void) {}
OPD_FALLBACK uint64_t sm8845_ufs_get_io_ops(void) { return 0; }
OPD_FALLBACK uint32_t sm8845_ufs_get_inflight(void) { return 0; }
OPD_FALLBACK void sm8845_ufs_set_io_boost_hook(void (*fn)(void)) {}
OPD_FALLBACK void sm8845_ufs_coherent_check(void) {}
OPD_FALLBACK void sm8845_ufs_store_stats(uint64_t *writes, uint64_t *blocks, uint64_t *syncs) {
    if (writes) *writes = 0;
    if (blocks) *blocks = 0;
    if (syncs) *syncs = 0;
}
OPD_FALLBACK int sm8845_ufs_esp_get_info(uint64_t *first_lba, uint64_t *blocks,
                                         int *rw_active, uint32_t *lease_rem_sec) {
    if (first_lba) *first_lba = 0;
    if (blocks) *blocks = 0;
    if (rw_active) *rw_active = 0;
    if (lease_rem_sec) *lease_rem_sec = 0;
    return 0;
}
OPD_FALLBACK int sm8845_ufs_esp_set_lease(uint32_t seconds) { return -1; }
OPD_FALLBACK void opd2515_esp_notify_rw_changed(void) {}
OPD_FALLBACK const char *opd2515_root_policies_get_sha256(void) { return ""; }
OPD_FALLBACK const char *opd2515_root_policies_get_content_sha256(void) { return ""; }
OPD_FALLBACK uint32_t opd2515_fb_perf_get_snapshot(uint16_t *outFpsX10, uint16_t *outDistinctFpsX10,
                                                   uint32_t *outP50Us, uint32_t *outP99Us,
                                                   uint32_t *outIn2p95Us, uint32_t *outScanOvl) {
    if (outFpsX10) *outFpsX10 = 0;
    if (outDistinctFpsX10) *outDistinctFpsX10 = 0;
    if (outP50Us) *outP50Us = 0;
    if (outP99Us) *outP99Us = 0;
    if (outIn2p95Us) *outIn2p95Us = 0;
    if (outScanOvl) *outScanOvl = 0;
    return 0;
}
OPD_FALLBACK uint32_t opd2515_fb_perf_get_mode(void) { return 0; }
OPD_FALLBACK void opd2515_fb_perf_set_mode(uint32_t mode) {}
OPD_FALLBACK void opd2515_fb_notify_blank_suppressed(void) {}
OPD_FALLBACK volatile uint32_t opd2515_ui_swap_mask;
OPD_FALLBACK int opd2515_sleep_enabled(void) { return 0; }
OPD_FALLBACK int opd2515_sleep_is_active(void) { return 0; }
OPD_FALLBACK int opd2515_touch_quiesce_for_sleep(int quiesce) { (void)quiesce; return 0; }
OPD_FALLBACK int opd2515_touch_wake_set(int on) { (void)on; return 0; }
OPD_FALLBACK int opd2515_touch_should_wake(void) { return 0; }

#undef OPD_FALLBACK
