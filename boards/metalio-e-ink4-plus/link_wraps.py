Import("env")

# Wrap legacy NimBLE GAP advertising calls to extended advertising on ESP32-S31
# without altering CCFLAGS/CPPDEFINES (keeps incremental rebuilds fast).
env.Append(
    LINKFLAGS=[
        "-Wl,--wrap=ble_gap_adv_set_data",
        "-Wl,--wrap=ble_gap_adv_rsp_set_data",
        "-Wl,--wrap=ble_gap_adv_start",
        "-Wl,--wrap=ble_gap_adv_stop",
        "-Wl,--wrap=ble_gap_adv_active",
        "-Wl,--wrap=nimble_mem_calloc",
        "-Wl,--wrap=nimble_mem_realloc",
    ]
)
