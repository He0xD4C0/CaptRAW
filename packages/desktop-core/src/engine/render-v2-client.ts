// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// Shell-side engine package re-export of the v2 control client.
export {
  RenderV2Client,
  RenderV2JsonlRpc,
  RenderV2RpcError,
} from '@captraw/contracts/render-v2';
export type {
  RenderV2Transport,
  LeaseIdentityV2,
  RenderEventDispositionV2,
  RenderV2JsonlWrite,
  RenderV2IncomingLine,
} from '@captraw/contracts/render-v2';
