// SPDX-License-Identifier: MIT
#pragma once
// VidMm owns the table pages only for this operation, including failed walks.
struct EPI_PT_SCOPE
{
    EPI_WDDM* W;
    ~EPI_PT_SCOPE() { EpiPtCacheFlush(W); }
};
