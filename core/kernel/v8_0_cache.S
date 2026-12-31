/* SPDX-License-Identifier: MIT */
/* XNU's CleanPoU_DcacheRegion(x0 = address, x1 = length) for cores whose instruction fetches don't see the data
 * cache (CTR_EL0.IDC = 0, as the Pi 4's Cortex-A72). In vma2 26B131 it is only "dsb sy; ret" (0xfffffe0009ecd564):
 * Apple's cores have IDC = 1. InvalidatePoU_IcacheRegion calls it before IC IVAU, so new code left in the data
 * cache ran as the old bytes. Cleans by 64-byte line to the point of unification. Its caller goes on with x0 and
 * x1, so only x9 and x10 change. */
.text
.global v8_clean_pou_dcache_region
.balign 4
v8_clean_pou_dcache_region:
    dsb  sy
    cbz  x1, 2f
    bic  x9, x0, #63
    add  x10, x0, x1
1:  dc   cvau, x9
    add  x9, x9, #64
    cmp  x9, x10
    b.lo 1b
2:  dsb  ish
    ret
