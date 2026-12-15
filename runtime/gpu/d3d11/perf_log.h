#pragma once
// A speed line in the log every 10 seconds, so that a player's log shows what limits the frame
// rate (issue #20): frames per second, the GPU's time per frame and the busiest threads.
// Always on under Android; TENCHU_TRACE=perf elsewhere.
#include <d3d11.h>

#include <cstdint>

namespace tz::gpu::perf {

// Command processor thread only. First draw of a frame (later calls in the frame do nothing).
void frameBegin(ID3D11Device* device, ID3D11DeviceContext* context);
// All of the frame's GPU work is recorded: right before Present.
void frameEnd(ID3D11DeviceContext* context);
// After Present, with the frame's draw count.
void framePresented(ID3D11DeviceContext* context, uint64_t draws);

}  // namespace tz::gpu::perf
