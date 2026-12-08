# Known issues

Defects and questionable behaviour found by code review of libzb, to fix
on the `master` branch.

**None of these is fixed on `factory-original`, on purpose.** That branch
keeps the factory firmware's behaviour, defects included, and its build
is checked against a fixed reference image, so fixing any item changes it. After a fix, the firmware needs a hardware test on the
outlet.

Each item is also described in a comment at the code it concerns. "Telink"
means the behaviour matches Telink's own library or SDK code, so the outlet's
factory firmware has it too.

Status of every item: **found by code review, not yet confirmed by a test.**
Severity is a first estimate: **high** (security, memory corruption, hangs),
**medium** (wrong protocol behaviour), **low** (cosmetic, unreachable,
misleading names).

---

## libzb — security

### ZB-SEC-1 NWK replay check accepts a repeated frame counter — high
`src/ss_nwkEnDecrypt.c`, `ss_nwkDecryptFrame`. A frame is rejected only when
its counter is *lower* than the stored one, and the stored value becomes the
received counter, not counter + 1. A frame repeating the last accepted
counter is therefore accepted (replay). The APS path stores counter + 1.

### ZB-SEC-2 APS frame counter advances before authentication — high
`src/ss_apsEnDecrypt.c`, `ss_apsDecryptFrame`. The incoming counter is moved
on before the CCM check, so a forged frame that fails authentication still
advances it, which can lock out later genuine frames. The frame-counter
failure path also leaks the factory-new backup buffer.

### ZB-SEC-3 Short secured frame decrypts 252–255 bytes — high
`src/ss_tlCCM.c`, `ss_ccmDecryption`. `msgLen - 4` is narrowed to a byte, so
a secured frame shorter than its 4-byte MIC wraps around and processes up to
255 bytes. Related: `aes_ccmAuthTran` and `aes_ccmBaseTran` have u8 length
wraps (out of reach for current frame sizes), and the MIC comparison is not
constant-time.

### ZB-SEC-4 `ss_devKeyPairFind` returns uninitialised data — medium
`src/ss_apsSecurityME.c`. When nothing is found, an uninitialised local is
copied into `*pRec`. It also examines records whose NV read failed for
reasons other than NV_ITEM_NOT_FOUND.

### ZB-SEC-5 Key-hash failure falls back silently — medium
`src/ss_apsEnDecrypt.c`, `ss_apsSecureFrame`. If `ss_keyHash` fails, the frame
is secured with the unhashed link key instead of failing.

### ZB-SEC-6 Misleading names and codes — low
* `ss_securityModeSet` posts its sanity-check exception with code 0x33
  (NWK_NEIGHBOR_TABLE) and sets the mode anyway.
* `ss_keyHash`'s `key` and `data` parameter names are swapped relative to
  what they hold.
* Macro `SS_SEC_CTRL_EXT_NONCE` is really the APS frame-control security bit;
  `APS_TUNNEL_INNER_SECURITY` is really the ack-request bit.

---

## libzb — ZDO / ZDP

### ZB-ZDP-1 End-device bind reads the wrong byte; double answer — medium
`src/zdp_services.c`, `zdo_endDeviceBindIndicate`. Checks ASDU byte 9 (inside
the IEEE address) instead of byte 11 (the endpoint). Its invalid-endpoint
path answers twice, possibly through a null `ed_binding_ctx.pBuf`. The
end-device bind matcher can also overrun `matchedCluster[16]`.

### ZB-ZDP-2 `zdo_nwkUpdateNotifyRespSend` writes and reads past buffers — high
`src/zdp_services.c`. Writes one energy reading more than it allocated
(`<= cnt`), and its 224-byte `memcpy` of the scan confirm reads 16 bytes past
a 208-byte pool buffer (also noted in `include/mac_scan.h`).

### ZB-ZDP-3 Other ZDP defects — medium/low
* `zdo_mgmNwkUpdateIndicate`: the 0xff (set network manager) path does not
  free its buffer (leak).
* `zdo_parentAnnounceIndicateDelay`: the overflow rewrite writes at the
  wrong index.
* `zdo_mgmtLeaveIndicate` refuses with NWK status 0xc8, which is not a ZDP
  status code.
* Extended IEEE/NWK address responses: start index 0 and 1 return the same
  list.

### ZB-ZDO-1 Join candidate selection skips the first candidate — medium
`src/zdo_nwk_manager.c`, `zdo_nwk_candidateAssociateJoinStart`. With two or
more candidates, `desc[0]` is never tried and the last one is tried twice.
The join request names `aps_use_ext_panid` rather than the candidate's
extended PAN id.

### ZB-ZDO-2 Smaller ZDO issues — low
* `zdo_nwk_rejoin_req`: the fallback to `aps_channel_mask` can never run.
* `zb_info_save` is declared with an argument its definition does not take.
* `zdo_cb_register.h` does not declare `zdo_touchLinkCbRegister` or
  `zdo_af_get_accept_nwk_update_channel`.

---

## libzb — APS, AF, core

### ZB-APS-1 Reassembly misplaces blocks beyond the second — medium
`src/aps_data.c`, `apsRcvingWindowHandling`. `pDst += (firstBlock + i) *
blockSize` accumulates, so with more than two blocks per receive window
(`apsMaxWindowSize > 2`) the third block lands a block too far along.

### ZB-APS-2 Buffer leak on secured unicast to unknown IEEE — medium
`src/aps_data.c`, `aps_data_request`. When the destination's IEEE address is
unknown, a SECURITY_FAIL confirm is sent but the request buffer is never
freed.

### ZB-APS-3 Unbind skips a duplicate pair — low
`src/aps_me.c`, `aps_me_unbind_req`. The index advances after removing a
pair, so a duplicate that slides into the freed slot is not examined.

### ZB-APS-4 Possible stack overwrite in binding-table NV init — medium
`src/aps_me.c`, `aps_bindingTblNvInit`. The ITEM_FIELD_IDLE query passes
length `sizeof(rec)` (10) with a 3-byte `itemIfno_t` buffer; harmful if
`nv_flashReadNew` writes `len` bytes. Also adds address-map entries with
0xffff where `aps_me_bind_req` uses 0xfffe.

### ZB-APS-5 Tunnelled commands never request an ack — low
`apsTxDataPost` stores `ackRequired` in a 1-bit field; `ss_apsTunnelCmdHandle`
passes `pAsdu[9] & 0x40`, which truncates to 0.

### ZB-CORE-1 Full task queue accepts another push after wrap — high
`src/zb_task_queue.c`, `tl_zbTaskQPush`. The fullness test is a signed,
unmasked `writeIdx - readIdx`; once the write index has wrapped (e.g.
write=0, read=224), a full queue accepts a push and overwrites the oldest
task.

### ZB-CORE-2 `tl_zbPrimitivePost` writes through NULL — medium
`src/zb_task_queue.c`. Raises an exception for a NULL buffer, then writes through
it anyway (address 192) and pushes the task.

### ZB-CORE-3 Smaller core issues — low
* `bdb_scanCfg` counts channels over 15 bits, so channel 26 is scanned but
  left out of the scan-interval calculation.
* `af_aps_data_entry` computes the message size in a u8 (harmless for
  unfragmented frames).

---

## libzb — NWK

### ZB-NWK-1 Network formation can loop forever — high
`src/nwk_formation.c`, `tl_zbNwkFormationActiveScanConfirm`. If the configured
PAN id and the next one are both in use on the chosen channel, the PAN-id
search never ends. Telink.

### ZB-NWK-2 Address-map entries reused for unknown short addresses — medium
`src/nwk_addr_map.c`, `tl_addrByShort` → `tl_zbNwkAddrMapAdd`. Lookups for
unmapped short addresses all land on one entry (added with an all-zero IEEE
address and found again by it), overwriting the previous short address.
`tl_addrByShort` never reads its `pExtAddr`.

### ZB-NWK-3 Receive parser trusts lengths — high
`src/nwk_data.c`, `tl_zbMacMcpsDataIndicationHandler`. NWK command payload
lengths are not checked before fields are read. A route reply's responder
IEEE address is always read from payload+16, even when the originator IEEE
address is absent.

### ZB-NWK-4 Ignored results during joins — medium
* `tl_zbNwkJoinAccept__clone0` does not roll back an address-map add when the
  neighbour update fails.
* `tl_zbMacMlmeAssociateConfirmHandler` ignores the result of adding its own
  address-map entry.
* `tl_zbNwkRejoinRespCmdHandler` ignores both address-map results and the
  neighbour update result, and does not set `ctx.parent`.
* `tl_zbNwkNlmeJoinRequestHandler` uses up a candidate's `potentialParent`
  bit even when it then rejects the request (already joined).

### ZB-NWK-5 Unhandled primitives leak buffers — medium
`src/nwk.c`, `tl_zbNwkTaskProc`. A primitive with no handler (including
NLME-GET/SET, whose table entries are null) is never freed.

### ZB-NWK-6 Parked frames never expire — medium
`src/nwk_pend.c`, `nwkDataPendPeriodic` is never called (not on
second_clock.c's list), so frames waiting for route discovery leave the table
only through `nwkDiscDataPendSend` or `nwkDiscDataPendClear`.

### ZB-NWK-7 Other NWK behaviour — low/medium
* `nwkPermitJoinEn` returns false for a permit-join window opened with
  duration 255 (no timer is armed).
* `tl_zbNwkNlmeResetRequestHandler` confirms SUCCESS when it refuses the
  reset (not idle, or joined).
* PAN-id conflict resolution (`tl_zbNwkPanidConflictProcess`,
  `nwkReportCmdHandler`) draws a full 16-bit random PAN id: not limited to
  0x0000–0x3fff, 0xffff not excluded.
* `tl_zbNwkNlmeRouteDiscRequestHandler` refuses a broadcast destination with
  status MANY_TO_ONE_ROUTE_FAILURE.
* `tl_zbNwkFormationEdScanConfirm` judges channel energy only on 11–25;
  channel 26 is never filtered.
* `joined_pro` (`tl_zbNwkParentChoose`) is set exactly when the network is
  *not* PRO; the device then drops router capability, refuses beacon and
  association requests and MLME-START. Check the intent; at least rename.

---

## libzb — MAC

### ZB-MAC-1 NULL write in `macDataPendingListManage` — medium
`src/mac_indirect_data.c`. The NULL test guards only the state read;
`pEntry->status` is written unconditionally.

### ZB-MAC-2 Interrupts left disabled after a CSMA timer error — high
`src/mac_trx.c`, `mac_trxTask`. If `drv_hwTmr_set` fails during CSMA-CA,
interrupts are disabled, an exception is posted, and they are never
re-enabled.

### ZB-MAC-3 CSMA-CA deviates from IEEE 802.15.4 — medium
`src/mac_trx.c`. The first attempt runs CCA with no random backoff; later
backoffs use `rand % (2^BE - 1)` instead of 0..2^BE−1;
`macMaxFrameTotalWaitTime` is computed as (backoff sum + 1) × 296 symbols;
the ack wait is a fixed 2 ms. Telink.

### ZB-MAC-4 Short address taken from a failed association — medium
`src/mac_mlme.c`, `tl_zbMlmeCmdAssociateRespRecvd`. The PIB short
address is written from any association response, including unsuccessful
ones.

### ZB-MAC-5 Other MAC behaviour — low
* `tl_zbMacPendingDataCheck` stops at the first matching entry: SENDING or
  EXPIRED answers "nothing pending" even when a later entry could be sent.
* Scan durations above 7 are refused (the standard allows 14); passive scans
  are rejected as an invalid parameter.
* `tl_zbPhyMldeIndication`: with PAN id compression, `srcPanId` is not
  written and keeps stale bytes.
