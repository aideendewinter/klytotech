// The RHI's global bindless heap. Binding numbers must match VK_BIND_* in
// engine/rhi/vulkan/vk_internal.h. Indices come from kly_rhi_*_bindless(),
// passed through push constants or storage buffers.
module bindless;

[[vk::binding(0, 0)]] public Texture2D g_textures[];
[[vk::binding(1, 0)]] public SamplerState g_samplers[];
[[vk::binding(2, 0)]] public RWByteAddressBuffer g_buffers[];
[[vk::binding(3, 0)]] [[vk::image_format("r32f")]] public RWTexture2D<float> g_images_r32f[];

// Storage buffers are untyped: Load<T>/Store<T> at byte offsets.
public RWByteAddressBuffer buf(uint index) { return g_buffers[NonUniformResourceIndex(index)]; }
public Texture2D tex(uint index) { return g_textures[NonUniformResourceIndex(index)]; }
public SamplerState smp(uint index) { return g_samplers[NonUniformResourceIndex(index)]; }
public RWTexture2D<float> img_r32f(uint index) { return g_images_r32f[NonUniformResourceIndex(index)]; }

// Three words at a byte offset, read one by one. (slangc -O2 turns
// RWByteAddressBuffer.Load3 at a constant offset that is a multiple of 12
// into an element of a uint3 array whose stride is 16, so Load3(912) read
// the 12 bytes at 1216: every 12-byte read goes through this instead.)
public uint3 load3(RWByteAddressBuffer b, uint offset) { return uint3(b.Load(offset), b.Load(offset + 4), b.Load(offset + 8)); }
