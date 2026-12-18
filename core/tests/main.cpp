#include "test.hpp"

void test_sha256();
void test_zstd();
void test_json();
void test_util();
void test_snapshot_and_fingerprint();
void test_recipe();
void test_first_sync_and_follow();
void test_pruning_per_device();
void test_conflict_keeps_both();
void test_restore();
void test_failures_leave_things_safe();
void test_hostile_cloud_paths();
void test_backups_pruned_and_state_survives();
void test_drive_sign_in();
void test_drive_files();
void test_drive_auth_and_retries();
void test_drive_paging_and_duplicates();
void test_sync_over_drive();
void test_transform_steps();
void test_recipe_transforms();
void test_sync_with_conversion();
void test_conversion_needs_codec_and_older_state();
void test_probe();
void test_streaming_download();
void test_httpwire();
void test_overlay_model();
void test_three_devices();
void test_summary();
void test_multi_device_fuzz();
void test_parser_fuzz();
void test_update();
void test_carryover();
void test_carryover_restore();
void test_gamedb();
void test_rclone();
void test_launch();
void test_sync_carryover();
void test_drive_streaming();
void test_carryover_library();
void test_carryover_trash();
void test_carryover_leftovers();
void test_carryover_devices_edit();
void test_carryover_slots_edit();
void test_carryover_several_slots();
void test_fixtures();

struct Case { const char *name; void (*run)(); };

int main()
{
    const Case cases[] = {
        {"sha256", test_sha256}, {"compressed saves", test_zstd}, {"json", test_json}, {"util", test_util},
        {"snapshot and fingerprint", test_snapshot_and_fingerprint}, {"recipe", test_recipe},
        {"first sync and follow", test_first_sync_and_follow}, {"per-device pruning", test_pruning_per_device},
        {"conflicts keep both", test_conflict_keeps_both}, {"restore", test_restore},
        {"failures stay safe", test_failures_leave_things_safe}, {"hostile cloud paths", test_hostile_cloud_paths},
        {"backups pruned", test_backups_pruned_and_state_survives},
        {"drive sign-in", test_drive_sign_in}, {"drive files", test_drive_files},
        {"drive auth and retries", test_drive_auth_and_retries}, {"drive paging and duplicates", test_drive_paging_and_duplicates},
        {"sync over drive", test_sync_over_drive},
        {"transform steps", test_transform_steps}, {"recipe transforms", test_recipe_transforms},
        {"sync with conversion", test_sync_with_conversion}, {"codec needed, older state", test_conversion_needs_codec_and_older_state},
        {"cheap probe", test_probe}, {"streaming download", test_streaming_download}, {"http wire format", test_httpwire}, {"overlay model", test_overlay_model}, {"three devices, real recipes", test_three_devices}, {"save summary", test_summary}, {"multi-device random walk", test_multi_device_fuzz}, {"parser fuzzing", test_parser_fuzz}, {"updates", test_update}, {"drive streaming", test_drive_streaming}, {"game database", test_gamedb}, {"carryover login (rclone.conf)", test_rclone}, {"launching games", test_launch}, {"carryover layout", test_carryover}, {"restore from carryover backups", test_carryover_restore}, {"sync over carryover layout", test_sync_carryover}, {"carryover library", test_carryover_library}, {"carryover trash", test_carryover_trash}, {"carryover leftovers", test_carryover_leftovers}, {"carryover forget and take over", test_carryover_devices_edit}, {"carryover save locations", test_carryover_slots_edit}, {"carryover several slots", test_carryover_several_slots}, {"shared fixtures", test_fixtures},
    };
    for (const Case &c : cases)
    {
        const int before = gsstest::failures();
        c.run();
        std::printf("%-28s %s\n", c.name, gsstest::failures() == before ? "ok" : "FAILED");
    }
    std::printf("\n%d checks, %d failed\n", gsstest::checks(), gsstest::failures());
    return gsstest::failures() == 0 ? 0 : 1;
}
