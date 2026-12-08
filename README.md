# libzb — the Zigbee PRO stack

This is an open source reconstruction of Telink's closed-source `libzb_router.a`
library from the Telink Zigbee SDK for the TLSR8258:
The library contains everything between the radio driver and the application:
the IEEE 802.15.4 MAC, the Zigbee network layer (NWK), the application support
sublayer (APS) and application framework, the Zigbee Device Object (ZDO) and device
profile (ZDP), the stack's security (CCM\*, key management, the trust
centre exchanges) and the Green Power stubs.

## Contents

- **MAC** (IEEE 802.15.4-2006): `mac.c` (the MAC task, PIB, confirm routing
  and receive dispatch), `mac_trx.c` (transmit ring, unslotted CSMA-CA,
  acknowledgement waits, the receive filter the radio interrupt calls),
  `mac_common.c` (MAC header build and parse), `mac_data.c` (MCPS-DATA),
  `mac_mlme.c` (MLME requests and received MAC commands), `mac_scan.c`
  (energy-detect, active and orphan scans), `mac_associate.c` (association
  and disassociation), `mac_cr_coordinator.c` (beacons and coordinator
  realignment), `mac_indirect_data.c` (the pending-data queue for sleeping
  children, and polling a parent).
- **NWK**: `nwk.c` (task and core), `nwk_data.c` (data service and
  forwarding), `nwk_nlme.c` (NLME primitives), `nwk_discovery.c`,
  `nwk_formation.c`, `nwk_join.c`, `nwk_leave.c`, `nwk_permit_joining.c`,
  `nwk_neighbor.c` (neighbour tables), `nwk_addr_map.c`,
  `nwk_address_assign.c` (stochastic addressing), `nwk_addr_conflict.c`,
  `nwk_panid_conflict.c`, `nwk_routing.c` (routing table),
  `nwk_route_disc.c` (route discovery, many-to-one and route records),
  `nwk_pend.c` (frames waiting on route discovery), `nwk_brc.c` (broadcast
  transactions), `nwk_endDev_timeout.c` (end device timeout negotiation).
- **APS and AF**: `aps.c` (receive dispatch and start-up), `aps_data.c`
  (data and command service, acknowledgements, fragmentation), `aps_me.c`
  (binding table and AIB), `zb_af_data.c` (the application framework's data
  path).
- **ZDO and ZDP**: `zdo.c` (configuration and callback registration),
  `zdo_nwk_manager.c` (network manager: discovery, join, rejoin, leave),
  `zdp_services.c` (device profile server and client services),
  `bdb_base.c` (the stack side of Base Device Behavior).
- **Security**: `ss_tlCCM.c` (CCM\* and the MMO hash), `ss_nwkEnDecrypt.c`
  and `ss_apsEnDecrypt.c` (frame protection), `ss_apsSecurityME.c` (the
  APS security management entity), `ss_zdoSecurityME.c` (the ZDO's side:
  trust centre and joining-device security).
- **Green Power**: `cGP_stub.c` (between the MAC and the dGP stub),
  `dGP_stub.c` (GPDF parsing and building, the transmit queue, CCM\*
  checking of received frames), `gp_base.c` (proxy base).
- **Infrastructure**: `zb_initialize.c` (bringing the stack up),
  `zb_task_queue.c` (task queues and the scheduler), `zb_buffer.c` (the
  buffer pool), `second_clock.c` (the one-second housekeeping clock),
  `zb_api.c` (the public convenience API).

## Layout

```
src/        one .c per archive member
include/    the stack's own headers, the headers that restate the SDK's
            declarations (sdk_*.h and the type headers named after SDK
            structures), and the interface shared with the firmware
```

Each `src/*.c` has an interface header of the same or a closely related
name in `include/`. The MAC's shared types are in `mac_receive.h`,
`mac_data_primitives.h`, `mac_primitives.h`, `mac_request.h`,
`mac_indirect.h`, `mac_tx.h` and `mac_scan.h`, and its global state is
declared in `mac_state_data.h`.

## Building

The library needs the TC32 compiler, its own `include/`, and
libdrv's `include/` (the AES engine and the chip registers) and
tc32-common's `include/` (the base types and `fw.h`). Every file is compiled
with the firmware's flags (`cmake/compile_flags.txt` of tc32-common or of the firmware), `-fpack-struct`
among them: the structure layouts and offsets in the comments assume it.

On its own: clone with `--recurse-submodules` (or run
`git submodule update --init`) to get the submodules in `deps/`
(`tc32-common`, `libdrv`), copy `deps/tc32-common/environment.example.txt` to
`environment.txt` and set the paths, then
`cmake -G Ninja -S . -B build/cmake` and `cmake --build build/cmake`, or
`python build.py`. The firmware builds it from its `external/libzb`
submodule instead.

## What the rest of the firmware provides

libzb is the stack proper. It links against:

- the Telink Zigbee SDK sources in the firmware's `external/SDK/` (or the firmware's own versions
  of them): the OS layer (`ev_*` timers, buffers and polls), the drivers
  (`drv_*`, NV storage), the radio PHY (`rf_*`, `zigbee/mac/mac_phy.c`),
  the AF descriptors, APS groups, BDB, the Green Power proxy table and ZCL,
  and `zb_config.c`, which sizes the stack's tables
  (`TL_ZB_NEIGHBOR_TABLE_SIZE`, `ROUTING_TABLE_SIZE`, `ZB_BUF_POOL_SIZE`,
  `MAC_TX_QUEUE_SIZE` and the rest) and defines the PIB and NIB defaults;
- `libdrv` for AES, interrupt masking, hardware timers and random numbers;
- `libsoftfp` (or the compiler's runtime) for integer division.

The headers in `include/` that describe what the firmware supplies or
registers are `drv_callbacks.h` (GPIO, hardware-timer and poll callback
types), `ev_init.h` and `ev_timer_model.h` (the OS layer), `rf_phy_api.h`
and `rf_cca.h` (the radio PHY), `app_zcl_tables.h` and `zcl_types.h` (the
application endpoint's tables and the ZCL types), `nv_item_info.h` (NV
restore), `security_keys.h` (the well-known keys) and `sys_diags.h` (the
diagnostic counters). The application registers its MAC hooks with
`mac_appIndCbRegister`, its ZDO and BDB callbacks through `zdo.c` and
`bdb_base.c`, and its Green Power endpoint with `gpStubCbInit`.

## Behaviour worth knowing

The comments in each file give the details. Among the less obvious points:

- **Primitives are written in place** over the pool buffer that carried the
  request or frame. A field the producer does not set keeps the bytes that
  were there; the type headers say which (for instance the `panId` of an
  MLME-COMM-STATUS.indication).
- **CSMA-CA differs from the standard.** The first attempt assesses the
  channel at once, with no backoff, and later backoffs are drawn from
  `rand % (2^BE - 1)` backoff periods rather than `0..2^BE - 1`.
  `macMaxFrameTotalWaitTime` is the backoff sum plus one, times 296
  symbols, rather than the standard's sum times `aUnitBackoffPeriod` plus
  `phyMaxFrameDuration`.
- **Scan durations above 7 are refused**, and passive scans are not
  supported.
- **`g_zbNwkCtx.joined_pro` means the opposite of its name**: it is set when
  the device joined a non-PRO (stack profile 1) network as an end device,
  and it stops the MAC answering beacon requests, association requests and
  start requests.
- **The short address of any association response** goes into the MAC PIB,
  whatever the response's status.
- **`zdo_nwkUpdateNotifyRespSend` copies a whole 224-byte
  MLME-SCAN.confirm**, 16 bytes beyond the end of a 208-byte pool slot
  (`mac_scan.h`).
- **A hardware-timer failure during CSMA-CA** posts an exception and leaves
  interrupts disabled.

## Conventions

The same as libsoftfp's (see its README). Every file starts with a
header comment, `<file> -- <what it is>.`, followed by a description of
what it provides and how it fits, then the licence notice. Then, in order:
`#include`s, macros, types, data, static functions, and the exported
functions; a declaration whose position matters (an object defined before
a header is included, or a unit's word-aligned view of an object) stays
where it is. Every function definition has a comment saying what it does
and, where the logic is not obvious, why, naming the IEEE 802.15.4 or
Zigbee specification section it implements. Code uses tabs, `if (x) {`,
`} else {`, and block comments (`/*`, ` * ...`, ` */`) for anything longer
than one line.

## Licences

| Files | Copyright | Licence |
|---|---|---|
| `src/*.c` and the headers declaring them | Telink Semiconductor (Shanghai) Co., Ltd. (`libzb_router.a`, whose behaviour they re-implement), the libzb authors | Apache 2.0 |
| `include/` headers restating SDK declarations (`sdk_*.h`, and the type headers that name the SDK file they restate) | Telink Semiconductor (Shanghai) Co., Ltd. (the Telink Zigbee SDK), the libzb authors | Apache 2.0 |

## Branches

- `factory-original` — the code as the outlet firmware's factory-original
  build uses it (tag `exact-1.0`). It is not changed in ways that change the
  generated code.
- `master` — the maintained version, where the issues in `ISSUES.md`
  get fixed. At present it is the same code.
