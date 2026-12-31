# SPDX-License-Identifier: MIT
"""The app's own sources and include folders, for build.py and tests/app/run_tests.py."""

DIRS = ["app/src/" + d for d in ("core", "ui", "cmd", "cards", "read", "write", "hf", "lf", "drive", "test", "net",
                                 "freq", "hw")]
# the firmware's link order
APP = ["app/src/" + f for f in (
    "core/main.c", "core/text.c", "core/fmt.c", "core/app.c", "cmd/cmd.c", "cmd/cmd_unit.c", "cmd/cmd_status.c",
    "cmd/cmd_file.c", "cmd/serial_out.c", "drive/sectors.c", "drive/diskio.c", "hw/hw.c", "ui/input.c", "hw/lcd.c",
    "ui/ui.c", "drive/update.c", "drive/usb.c", "drive/volume.c",
    "core/work.c", "core/battery.c", "core/screen.c", "core/settings.c", "ui/images.c", "ui/ui_list.c", "ui/ui_menu.c",
    "ui/ui_pages.c", "ui/ui_settings.c", "ui/ui_card.c", "ui/ui_saved.c", "cards/cards.c", "cards/cardfile.c",
    "cards/memcard.c",
    "drive/journal.c", "drive/session.c", "read/reading.c", "read/reading_search.c", "read/reading_lf.c", "read/reading_check.c",
    "lf/lf_rhythm.c", "lf/lf_edges.c", "lf/t5577.c", "write/write.c", "write/write_mf_blank.c", "write/write_mf_look.c",
    "write/write_mf_plan.c", "write/write_mf_compare.c", "write/write_mf_put.c", "write/write_mf_after.c",
    "write/blank.c", "cmd/cmd_write.c", "ui/ui_write.c", "ui/ui_erase.c", "ui/ui_phone.c", "write/write_lf.c",
    "write/write_lfx.c", "write/write_em.c", "lf/em4305.c", "cmd/cmd_em4305.c", "lf/id82.c", "hf/ntag.c",
    "cards/ntag_file.c", "cards/felica_file.c", "write/write_nt.c", "write/erase.c", "cmd/cmd_erase.c", "hf/mfc.c", "cards/keylist.c",
    "cards/keymem.c", "hf/pcraw.c", "cmd/cmd_pc.c", "cards/edit.c", "ui/ui_edit.c", "cmd/cmd_card.c",
    "write/write_nsc.c", "write/write_fel.c", "hf/nsc.c", "hw/nsc_hw.c",
    "hf/iso14443a.c", "hf/iso14443b.c", "hf/fm17580.c", "hf/felica.c", "hf/felica_read.c", "read/reading_felica.c", "cmd/cmd_felica.c", "hf/card_a.c", "hf/card_nt.c", "hf/card_fel.c", "hf/card_mfc.c", "hf/cardmode.c", "lf/em4100.c", "hw/rf_hw.c",
    "core/sound.c",
    "hw/buzzer_hw.c",
    "test/hwtest.c", "hw/hwtest_hw.c", "test/hwreport.c", "ui/ui_test_pages.c",
    "freq/freq.c", "hw/freq_hw.c", "ui/ui_freq.c", "ui/fonts.c", "drive/assets.c", "lf/lf_em.c", "cmd/cmd_freq.c",
    "lf/hitags.c", "cmd/cmd_hts.c", "lf/sim_lf.c", "lf/lf_hid.c", "lf/lf_fdxb.c", "lf/lf_id.c", "lf/sim.c", "lf/sim_save.c",
    "cmd/cmd_sim.c", "ui/ui_sim.c", "ui/ui_clone.c", "hf/crypto1.c", "hf/keyfind.c", "cmd/cmd_keys.c",
    "hf/capture.c", "hf/capture_save.c", "cmd/cmd_capture.c", "ui/ui_capture.c",
    "net/wifi.c", "hw/wifi_hw.c", "net/wifi_trace.c", "cmd/cmd_wifi.c", "ui/ui_wifi.c")]
# the board's registers; on the PC the fakes take their place, or registers in memory for lcd.c and rf_hw.c
HW = [s for s in APP if s.startswith("app/src/hw/")]
# the pages, built for the PC only with LVGL
PAGES = [s for s in APP if s.startswith("app/src/ui/") and s != "app/src/ui/input.c"]
# glue that only the unit builds
UNIT = ["app/src/core/main.c", "app/src/drive/usb.c"]
# what the logic tests build of the app
LOGIC = [s for s in APP if s not in HW + PAGES + UNIT]
