#include <stdio.h>
#include <stdlib.h>
// SPDX-License-Identifier: MIT
// queue.mm: command queues, command buffers and their compute and blit encoders (spec 04 §4.6, §4.7, §4.10).
//
// Execution model (T1, deliberately over-synchronized, R4.7.3 / R4.10.2): every command buffer is one or more
// Vulkan command buffers ("segments", split at encodeSignalEvent/encodeWaitForEvent) submitted to the process's
// single VkQueue; each segment starts with a full memory barrier (orders it after everything submitted before,
// R4.6.26) and ends with a barrier that makes writes visible to the host. A Serial compute encoder puts a barrier
// after every dispatch, every encoder ends with one. Each Metal queue has a serial submission queue (enqueue order,
// host waits for events) and a serial completion queue (completion in commit order, R4.6.22); scheduled handlers
// run on a queue of their own so they can call back into Metal (R4.6.23).
#import "runtime.h"
#include <thread>
#include <mach/mach_time.h>
#include <condition_variable>
#include <map>

#include "fillbytes.inc" // the SPIR-V of fillbytes.comp (glslc), for byte fills Vulkan cannot do

#import "encoders.h"
#include <string>
#include <sys/stat.h>
#import "texture.h"

static double hostTime()
{
	static mach_timebase_info_data_t tb;
	if (!tb.denom) mach_timebase_info(&tb);
	return (double)mach_absolute_time() * tb.numer / tb.denom / 1e9;
}

// ---- compute encoder -------------------------------------------------------------------------------------

struct AnaSlot {
	__strong AnaBuffer *buf = nil;
	uint64_t offset = 0, addr = 0;
	uint32_t len = 0;
};

@interface AnaComputeEncoder : AnaObject <MTLComputeCommandEncoder>
- (instancetype)initWithCommandBuffer:(AnaCommandBuffer *)cb dispatchType:(MTLDispatchType)t;
@end

@implementation AnaComputeEncoder {
	__weak AnaCommandBuffer *_cb;
	AnaVk *_vk;
	MTLDispatchType _type;
	AnaComputePipeline *_pipe;
	AnaSlot _slots[ANA_MAX_BUFFERS];
	uint32_t _tgmem[ANA_MAX_TG_ARGS];
	uint32_t _tex[ANA_MAX_TEXTURES], _texStorage[ANA_MAX_TEXTURES], _smp[ANA_MAX_SAMPLERS]; // bindless indices (0: none)
	VkPipeline _bound;
	BOOL _ended, _setBound;
}

- (instancetype)initWithCommandBuffer:(AnaCommandBuffer *)cb dispatchType:(MTLDispatchType)t
{
	if ((self = [super initWithDevice:cb.anaDevice])) {
		_cb = cb;
		_vk = cb.anaDevice.vk;
		_type = t;
		memset(_tgmem, 0, sizeof _tgmem);
	}
	return self;
}

- (MTLDispatchType)dispatchType { return _type; }
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i
{
	if (gTraceRes) anaTraceRes("cs texture[%lu] = %s", (unsigned long)i, anaTexDesc(t));
	if (i >= ANA_MAX_TEXTURES) return;
	AnaTexture *x = (AnaTexture *)t;
	_tex[i] = x ? x.sampledSlot : 0;
	_texStorage[i] = x ? x.storageSlot : 0;
	if (x) {
		[_cb keepObject:x];
		if (x.hasSurface) {
			[_cb useTexture:x];
			if (x.usage & MTLTextureUsageShaderWrite)
				[_cb wroteTexture:x];
		}
	}
}
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained *)t withRange:(NSRange)r
{
	for (NSUInteger k = 0; k < r.length; k++) [self setTexture:t[k] atIndex:r.location + k];
}
- (void)setSamplerState:(id<MTLSamplerState>)st atIndex:(NSUInteger)i
{
	if (i >= ANA_MAX_SAMPLERS) return;
	_smp[i] = st ? ((AnaSamplerState *)st).slot : 0;
	if (st) [_cb keepObject:st];
}
- (void)setSamplerState:(id<MTLSamplerState>)st lodMinClamp:(float)a lodMaxClamp:(float)b atIndex:(NSUInteger)i
{
	[self setSamplerState:st atIndex:i];
	if (st && i < ANA_MAX_SAMPLERS) _smp[i] = [(AnaSamplerState *)st slotWithLodMin:a max:b];
}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)st withRange:(NSRange)r
{
	for (NSUInteger k = 0; k < r.length; k++) [self setSamplerState:st[k] atIndex:r.location + k];
}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained *)st lodMinClamps:(const float *)a lodMaxClamps:(const float *)b
               withRange:(NSRange)r
{
	for (NSUInteger k = 0; k < r.length; k++)
		[self setSamplerState:st[k] lodMinClamp:a[k] lodMaxClamp:b[k] atIndex:r.location + k];
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state
{
	_pipe = (AnaComputePipeline *)state;
	[_cb keepObject:state];
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)i
{
	if (i >= ANA_MAX_BUFFERS) return;
	AnaBuffer *b = (AnaBuffer *)buffer;
	_slots[i].buf = b;
	_slots[i].offset = offset;
	_slots[i].addr = b ? b.gpuAddress + offset : 0;
	_slots[i].len = b && offset <= b.length ? (uint32_t)std::min<uint64_t>(UINT32_MAX, b.length - offset) : 0;
	if (b) [_cb keepBuffer:b];
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset attributeStride:(NSUInteger)s atIndex:(NSUInteger)i
{
	[self setBuffer:buffer offset:offset atIndex:i];
}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained *)buffers offsets:(const NSUInteger *)offsets withRange:(NSRange)r
{
	for (NSUInteger k = 0; k < r.length; k++)
		[self setBuffer:buffers[k] offset:offsets[k] atIndex:r.location + k];
}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained *)buffers offsets:(const NSUInteger *)offsets
  attributeStrides:(const NSUInteger *)strides withRange:(NSRange)r
{
	[self setBuffers:buffers offsets:offsets withRange:r];
}
- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)i
{
	if (i >= ANA_MAX_BUFFERS || !_slots[i].buf) return;
	[self setBuffer:_slots[i].buf offset:offset atIndex:i];
}
- (void)setBufferOffset:(NSUInteger)offset attributeStride:(NSUInteger)s atIndex:(NSUInteger)i { [self setBufferOffset:offset atIndex:i]; }
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)i
{
	if (i >= ANA_MAX_BUFFERS) return;
	_slots[i].buf = nil;
	_slots[i].addr = [_cb upload:bytes length:length]; // copied now (R4.7.4)
	_slots[i].len = (uint32_t)length;
}
- (void)setBytes:(const void *)bytes length:(NSUInteger)length attributeStride:(NSUInteger)s atIndex:(NSUInteger)i
{
	[self setBytes:bytes length:length atIndex:i];
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)i
{
	if (i < ANA_MAX_TG_ARGS) _tgmem[i] = (uint32_t)((length + 15) & ~(NSUInteger)15);
}

- (BOOL)dispatchCommon:(MTLSize)tg grid:(MTLSize)grid groups:(MTLSize)groups nonuniform:(BOOL)nu indirect:(AnaBuffer *)ind
                offset:(NSUInteger)indOff
{
	if (_ended || !_pipe) {
		anaLog("dispatch %s", _ended ? "after endEncoding" : "without a pipeline");
		return NO;
	}
	NSString *err = nil;
	if (gTraceRes) anaTraceRes("dispatch %s grid %lux%lux%lu tg %lux%lux%lu", _pipe.info.name.c_str(), (unsigned long)grid.width,
	                           (unsigned long)grid.height, (unsigned long)grid.depth, (unsigned long)tg.width, (unsigned long)tg.height,
	                           (unsigned long)tg.depth);
	VkPipeline p = [_pipe variantForSize:tg tgmem:_tgmem error:&err];
	if (!p) {
		anaLog("dispatch of %s skipped: %s", _pipe.info.name.c_str(), err.UTF8String);
		return NO;
	}
	ana_args a{};
	uint64_t zero = _vk->zeroAddr();
	for (int i = 0; i < ANA_MAX_BUFFERS; i++) {
		a.buffer_addr[i] = _slots[i].addr ? _slots[i].addr : zero; // length stays 0: reads give 0, writes are dropped
		a.buffer_len[i] = _slots[i].len;
	}
	a.grid[0] = (uint32_t)grid.width; a.grid[1] = (uint32_t)grid.height; a.grid[2] = (uint32_t)grid.depth;
	a.tg_size[0] = (uint32_t)tg.width; a.tg_size[1] = (uint32_t)tg.height; a.tg_size[2] = (uint32_t)tg.depth;
	a.tg_count[0] = (uint32_t)groups.width; a.tg_count[1] = (uint32_t)groups.height; a.tg_count[2] = (uint32_t)groups.depth;
	a.flags = (nu ? ANA_ARGS_NONUNIFORM : 0) | (ind ? ANA_ARGS_GRID_FROM_COUNT : 0);
	memcpy(a.texture, _tex, sizeof _tex);
	memcpy(a.texture_storage, _texStorage, sizeof _texStorage);
	memcpy(a.sampler, _smp, sizeof _smp);
	if (_pipe.constData) {
		a.const_addr = _pipe.constData->a.addr;
		[_cb keepObject:_pipe];
	}
	VkCommandBuffer cb = [_cb vkcb];
	if (p != _bound) {
		_vk->vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
		_bound = p;
	}
	if (!_setBound && _vk->descSet) {
		_vk->vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, _vk->layout, 0, 1, &_vk->descSet, 0, nullptr);
		_setBound = YES;
	}
	if (ind) {
		VkBuffer argsBuf = VK_NULL_HANDLE;
		uint64_t argsOff = 0;
		uint64_t argsAddr = [_cb upload:&a length:sizeof a buffer:&argsBuf offset:&argsOff];
		if (!argsAddr)
			return NO;
		// the indirect group counts also go into the argument block, for the grid builtins
		[_cb keepBuffer:ind];
		VkBufferCopy c{indOff, argsOff + ANA_ARGS_OFF_TGCOUNT, 12};
		_vk->vkCmdCopyBuffer(cb, ind.mem->a.buf, argsBuf, 1, &c);
		fullBarrier(_vk, cb);
		_vk->vkCmdPushConstants(cb, _vk->layout, VK_SHADER_STAGE_ALL, 0, 8, &argsAddr);
		_vk->vkCmdDispatchIndirect(cb, ind.mem->a.buf, indOff);
	} else {
		// counts past the device's limit run as several dispatches, each with its group base in its argument
		// block (R4.7.12; lavapipe allows 65535 groups per axis: a 16 MiB histogram needs 65536)
		const uint32_t *mx = _vk->props.limits.maxComputeWorkGroupCount;
		uint64_t n[3] = {groups.width, groups.height, groups.depth};
		for (uint64_t z = 0; z < n[2]; z += mx[2])
			for (uint64_t y = 0; y < n[1]; y += mx[1])
				for (uint64_t x = 0; x < n[0]; x += mx[0]) {
					a.tg_base[0] = (uint32_t)x;
					a.tg_base[1] = (uint32_t)y;
					a.tg_base[2] = (uint32_t)z;
					uint64_t argsAddr = [_cb upload:&a length:sizeof a];
					if (!argsAddr)
						return NO;
					_vk->vkCmdPushConstants(cb, _vk->layout, VK_SHADER_STAGE_ALL, 0, 8, &argsAddr);
					_vk->vkCmdDispatch(cb, (uint32_t)std::min<uint64_t>(mx[0], n[0] - x), (uint32_t)std::min<uint64_t>(mx[1], n[1] - y),
					                   (uint32_t)std::min<uint64_t>(mx[2], n[2] - z));
				}
	}
	if (_type == MTLDispatchTypeSerial)
		fullBarrier(_vk, cb); // Serial: each dispatch sees the previous one's writes (R4.7.10)
	return YES;
}

- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)tg
{
	MTLSize grid = MTLSizeMake(groups.width * tg.width, groups.height * tg.height, groups.depth * tg.depth);
	[self dispatchCommon:tg grid:grid groups:groups nonuniform:NO indirect:nil offset:0];
}
- (void)dispatchThreads:(MTLSize)threads threadsPerThreadgroup:(MTLSize)tg
{
	if (!tg.width || !tg.height || !tg.depth) return;
	MTLSize groups = MTLSizeMake((threads.width + tg.width - 1) / tg.width, (threads.height + tg.height - 1) / tg.height,
	                             (threads.depth + tg.depth - 1) / tg.depth);
	BOOL nu = threads.width % tg.width || threads.height % tg.height || threads.depth % tg.depth;
	[self dispatchCommon:tg grid:threads groups:groups nonuniform:nu indirect:nil offset:0];
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)buf indirectBufferOffset:(NSUInteger)off threadsPerThreadgroup:(MTLSize)tg
{
	[self dispatchCommon:tg grid:MTLSizeMake(0, 0, 0) groups:MTLSizeMake(0, 0, 0) nonuniform:NO indirect:(AnaBuffer *)buf offset:off];
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope { fullBarrier(_vk, [_cb vkcb]); }
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained *)r count:(NSUInteger)n { fullBarrier(_vk, [_cb vkcb]); }
// one queue + barriers at every encoder end order everything once both are submitted (R4.10.10); across queues
// a wait must not be submitted before the update it waits for (R4.10.11)
- (void)updateFence:(id<MTLFence>)f { [_cb fenceUpdated:(AnaFence *)f]; }
- (void)waitForFence:(id<MTLFence>)f { [_cb fenceWaited:(AnaFence *)f]; }
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u
{
	if ([(NSObject *)r isKindOfClass:[AnaBuffer class]]) [_cb keepBuffer:(AnaBuffer *)r];
}
- (void)useResources:(const id<MTLResource> __unsafe_unretained *)r count:(NSUInteger)n usage:(MTLResourceUsage)u
{
	for (NSUInteger i = 0; i < n; i++) [self useResource:r[i] usage:u];
}
- (void)useHeap:(id<MTLHeap>)h { [_cb keepObject:h]; }
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained *)h count:(NSUInteger)n {}
- (void)insertDebugSignpost:(NSString *)s {}
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
- (void)endEncoding
{
	if (_ended) return;
	_ended = YES;
	fullBarrier(_vk, [_cb vkcb]);
	[_cb encoderEnded];
}
@end

// ---- blit encoder ----------------------------------------------------------------------------------------

@interface AnaBlitEncoder : AnaObject <MTLBlitCommandEncoder>
- (instancetype)initWithCommandBuffer:(AnaCommandBuffer *)cb;
@end

@implementation AnaBlitEncoder {
	__weak AnaCommandBuffer *_cb;
	AnaVk *_vk;
	BOOL _ended;
}

- (instancetype)initWithCommandBuffer:(AnaCommandBuffer *)cb
{
	if ((self = [super initWithDevice:cb.anaDevice])) {
		_cb = cb;
		_vk = cb.anaDevice.vk;
	}
	return self;
}

- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)d size:(NSUInteger)n
{
	AnaBuffer *s = (AnaBuffer *)src, *t = (AnaBuffer *)dst;
	if (!s || !t || !n || so + n > s.length || d + n > t.length) {
		if (n) anaLog("copyFromBuffer: out of range");
		return;
	}
	[_cb keepBuffer:s];
	[_cb keepBuffer:t];
	VkBufferCopy c{so, d, n};
	_vk->vkCmdCopyBuffer([_cb vkcb], s.mem->a.buf, t.mem->a.buf, 1, &c);
	fullBarrier(_vk, [_cb vkcb]); // later blits see earlier ones' writes
}

// byte fills: vkCmdFillBuffer needs 4-aligned offset and size (R4.7.20); a small kernel writes the rest
- (void)fillBuffer:(id<MTLBuffer>)buffer range:(NSRange)range value:(uint8_t)value
{
	AnaBuffer *b = (AnaBuffer *)buffer;
	if (!b || !range.length || range.location + range.length > b.length) return;
	[_cb keepBuffer:b];
	VkCommandBuffer cb = [_cb vkcb];
	uint64_t lo = range.location, hi = range.location + range.length;
	uint64_t alo = (lo + 3) & ~3ull, ahi = hi & ~3ull;
	if (alo < ahi) {
		_vk->vkCmdFillBuffer(cb, b.mem->a.buf, alo, ahi - alo, value * 0x01010101u);
	} else
		alo = ahi = hi;
	auto edge = [&](uint64_t from, uint64_t to) {
		if (from >= to) return;
		static VkPipeline fill;
		static VkPipelineLayout fillLayout;
		static std::once_flag once;
		AnaVk *vk = _vk;
		std::call_once(once, [vk] {
			VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
			VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
			li.pushConstantRangeCount = 1;
			li.pPushConstantRanges = &pr;
			vk->vkCreatePipelineLayout(vk->dev, &li, nullptr, &fillLayout);
			VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			mi.codeSize = sizeof kFillBytes;
			mi.pCode = kFillBytes;
			VkShaderModule m;
			vk->vkCreateShaderModule(vk->dev, &mi, nullptr, &m);
			VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
			ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
			ci.stage.module = m;
			ci.stage.pName = "main";
			ci.layout = fillLayout;
			vk->vkCreateComputePipelines(vk->dev, VK_NULL_HANDLE, 1, &ci, nullptr, &fill);
			vk->vkDestroyShaderModule(vk->dev, m, nullptr);
		});
		struct { uint64_t addr; uint32_t count, value; } pc{b.gpuAddress + from, (uint32_t)(to - from), value};
		_vk->vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fill);
		_vk->vkCmdPushConstants(cb, fillLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &pc);
		_vk->vkCmdDispatch(cb, 1, 1, 1);
	};
	edge(lo, std::min(alo, hi));
	edge(std::max(ahi, alo), hi);
	fullBarrier(_vk, cb);
}
// ---- texture copies (R4.7.2x): Metal slices are array layers (cube faces count), 3D textures use origin.z ----
static VkImageSubresourceLayers subres(AnaTexture *t, NSUInteger slice, NSUInteger level, VkImageAspectFlags aspects)
{
	bool is3D = t.textureType == MTLTextureType3D;
	return {aspects, (uint32_t)(t.baseLevel + level), (uint32_t)(t.baseLayer + (is3D ? 0 : slice)), 1};
}
static VkImageAspectFlags copyAspects(AnaTexture *t, MTLBlitOption o)
{
	VkImageAspectFlags a = t.img->aspects;
	if (a == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) // buffer copies take one aspect
		a = (o & MTLBlitOptionStencilFromDepthStencil) || t.pixelFormat == MTLPixelFormatX32_Stencil8 ? VK_IMAGE_ASPECT_STENCIL_BIT
		                                                                                                : VK_IMAGE_ASPECT_DEPTH_BIT;
	return a;
}
- (void)useTex:(AnaTexture *)t written:(BOOL)w
{
	[_cb keepObject:t];
	if (t.hasSurface) {
		[_cb useTexture:t];
		if (w) [_cb wroteTexture:t];
	}
}
- (void)bufferImage:(AnaBuffer *)b offset:(NSUInteger)off bpr:(NSUInteger)bpr bpi:(NSUInteger)bpi texture:(AnaTexture *)t slice:(NSUInteger)slice
              level:(NSUInteger)level origin:(MTLOrigin)o size:(MTLSize)sz options:(MTLBlitOption)opt toImage:(BOOL)up
{
	if (gTraceRes) anaTraceRes("blit buffer(off %lu bpr %lu) %s tex %s (%ld,%ld %lux%lu)", (unsigned long)off, (unsigned long)bpr,
	                           up ? "->" : "<-", anaTexDesc(t), (long)o.x, (long)o.y, (unsigned long)sz.width, (unsigned long)sz.height);
	if (!b || !t || !t.img || !sz.width || !sz.height || !sz.depth) return; // (texture buffers: through their MTLBuffer)
	const AnaFormat *f = t.format;
	VkImageAspectFlags asp = copyAspects(t, opt);
	uint32_t texelBytes = asp == VK_IMAGE_ASPECT_STENCIL_BIT ? 1 : asp == VK_IMAGE_ASPECT_DEPTH_BIT && f->stencil ? 4 : f->bytes;
	[_cb keepBuffer:b];
	[self useTex:t written:up];
	bool is3D = t.textureType == MTLTextureType3D;
	NSUInteger layers = is3D ? 1 : sz.depth; // 2D copies with depth > 1 are invalid in Metal; treat as one
	VkBufferImageCopy c{};
	c.bufferOffset = off;
	c.bufferRowLength = bpr ? (uint32_t)(bpr / texelBytes * f->blockW) : 0;
	c.bufferImageHeight = bpr && bpi ? (uint32_t)(bpi / bpr * f->blockH) : 0;
	c.imageSubresource = subres(t, slice, level, asp);
	c.imageSubresource.layerCount = (uint32_t)layers;
	c.imageOffset = {(int32_t)o.x, (int32_t)o.y, (int32_t)(is3D ? o.z : 0)};
	c.imageExtent = {(uint32_t)sz.width, (uint32_t)sz.height, (uint32_t)(is3D ? sz.depth : 1)};
	VkCommandBuffer cb = [_cb vkcb];
	if (up)
		_vk->vkCmdCopyBufferToImage(cb, b.mem->a.buf, t.img->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
	else
		_vk->vkCmdCopyImageToBuffer(cb, t.img->image, VK_IMAGE_LAYOUT_GENERAL, b.mem->a.buf, 1, &c);
	fullBarrier(_vk, cb);
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so sourceBytesPerRow:(NSUInteger)bpr sourceBytesPerImage:(NSUInteger)bpi
            sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl
     destinationOrigin:(MTLOrigin)o options:(MTLBlitOption)opt
{
	[self bufferImage:(AnaBuffer *)src offset:so bpr:bpr bpi:bpi texture:(AnaTexture *)dst slice:ds level:dl origin:o size:sz options:opt toImage:YES];
}
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so sourceBytesPerRow:(NSUInteger)bpr sourceBytesPerImage:(NSUInteger)bpi
            sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl
     destinationOrigin:(MTLOrigin)o
{
	[self bufferImage:(AnaBuffer *)src offset:so bpr:bpr bpi:bpi texture:(AnaTexture *)dst slice:ds level:dl origin:o size:sz options:0 toImage:YES];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)o sourceSize:(MTLSize)sz
               toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)d destinationBytesPerRow:(NSUInteger)bpr
destinationBytesPerImage:(NSUInteger)bpi options:(MTLBlitOption)opt
{
	[self bufferImage:(AnaBuffer *)dst offset:d bpr:bpr bpi:bpi texture:(AnaTexture *)src slice:ss level:sl origin:o size:sz options:opt toImage:NO];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)o sourceSize:(MTLSize)sz
               toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)d destinationBytesPerRow:(NSUInteger)bpr
destinationBytesPerImage:(NSUInteger)bpi
{
	[self bufferImage:(AnaBuffer *)dst offset:d bpr:bpr bpi:bpi texture:(AnaTexture *)src slice:ss level:sl origin:o size:sz options:0 toImage:NO];
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)sz
              toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)dorg
{
	AnaTexture *s = (AnaTexture *)src, *t = (AnaTexture *)dst;
	if (gTraceRes) anaTraceRes("blit tex %s (%ld,%ld %lux%lu) -> tex %s (%ld,%ld)", anaTexDesc(s), (long)so.x, (long)so.y, (unsigned long)sz.width,
	                           (unsigned long)sz.height, anaTexDesc(t), (long)dorg.x, (long)dorg.y);
	if (!s || !t || !s.img || !t.img || !sz.width || !sz.height || !sz.depth) return;
	[self useTex:s written:NO];
	[self useTex:t written:YES];
	VkImageCopy c{};
	VkImageAspectFlags asp = s.img->aspects & t.img->aspects;
	c.srcSubresource = subres(s, ss, sl, asp);
	c.dstSubresource = subres(t, ds, dl, asp);
	bool s3 = s.textureType == MTLTextureType3D, t3 = t.textureType == MTLTextureType3D;
	c.srcOffset = {(int32_t)so.x, (int32_t)so.y, (int32_t)(s3 ? so.z : 0)};
	c.dstOffset = {(int32_t)dorg.x, (int32_t)dorg.y, (int32_t)(t3 ? dorg.z : 0)};
	c.extent = {(uint32_t)sz.width, (uint32_t)sz.height, (uint32_t)(s3 || t3 ? sz.depth : 1)};
	_vk->vkCmdCopyImage([_cb vkcb], s.img->image, VK_IMAGE_LAYOUT_GENERAL, t.img->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
	fullBarrier(_vk, [_cb vkcb]);
}
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl toTexture:(id<MTLTexture>)dst
       destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl sliceCount:(NSUInteger)n levelCount:(NSUInteger)lc
{
	AnaTexture *s = (AnaTexture *)src, *t = (AnaTexture *)dst;
	if (!s || !t) return;
	bool s3 = s.textureType == MTLTextureType3D;
	for (NSUInteger l = 0; l < lc; l++) {
		MTLSize sz = MTLSizeMake(MAX(1, s.width >> (sl + l)), MAX(1, s.height >> (sl + l)), s3 ? MAX(1, s.depth >> (sl + l)) : 1);
		for (NSUInteger k = 0; k < (s3 ? 1 : n); k++)
			[self copyFromTexture:src sourceSlice:ss + k sourceLevel:sl + l sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:sz toTexture:dst
			     destinationSlice:ds + k destinationLevel:dl + l destinationOrigin:MTLOriginMake(0, 0, 0)];
	}
}
- (void)copyFromTexture:(id<MTLTexture>)src toTexture:(id<MTLTexture>)dst
{
	AnaTexture *s = (AnaTexture *)src, *t = (AnaTexture *)dst;
	if (!s || !t) return;
	NSUInteger slices = s.textureType == MTLTextureType3D ? 1 : s.arrayLength * (s.textureType == MTLTextureTypeCube || s.textureType == MTLTextureTypeCubeArray ? 6 : 1);
	[self copyFromTexture:src sourceSlice:0 sourceLevel:0 toTexture:dst destinationSlice:0 destinationLevel:0 sliceCount:slices
	           levelCount:MIN(s.mipmapLevelCount, t.mipmapLevelCount)];
}
// mipmaps: each level from the one above with a linear blit (R4.7.2x; Metal leaves the filter to the GPU)
- (void)generateMipmapsForTexture:(id<MTLTexture>)tex
{
	AnaTexture *t = (AnaTexture *)tex;
	if (!t || !t.img || t.mipmapLevelCount < 2) return;
	[self useTex:t written:YES];
	VkCommandBuffer cb = [_cb vkcb];
	bool is3D = t.textureType == MTLTextureType3D;
	uint32_t layers = is3D ? 1 : (uint32_t)(t.arrayLength * (t.textureType == MTLTextureTypeCube || t.textureType == MTLTextureTypeCubeArray ? 6 : 1));
	VkFormatProperties fp{};
	_vk->vkGetPhysicalDeviceFormatProperties(_vk->phys, t.format->vk, &fp);
	VkFilter filter = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	for (uint32_t l = 1; l < t.mipmapLevelCount; l++) {
		VkImageBlit b{};
		b.srcSubresource = {t.img->aspects, t.baseLevel + l - 1, t.baseLayer, layers};
		b.dstSubresource = {t.img->aspects, t.baseLevel + l, t.baseLayer, layers};
		b.srcOffsets[1] = {(int32_t)MAX(1, t.width >> (l - 1)), (int32_t)MAX(1, t.height >> (l - 1)), is3D ? (int32_t)MAX(1, t.depth >> (l - 1)) : 1};
		b.dstOffsets[1] = {(int32_t)MAX(1, t.width >> l), (int32_t)MAX(1, t.height >> l), is3D ? (int32_t)MAX(1, t.depth >> l) : 1};
		_vk->vkCmdBlitImage(cb, t.img->image, VK_IMAGE_LAYOUT_GENERAL, t.img->image, VK_IMAGE_LAYOUT_GENERAL, 1, &b, filter);
		fullBarrier(_vk, cb);
	}
}
- (void)synchronizeResource:(id<MTLResource>)r {}
- (void)synchronizeTexture:(id<MTLTexture>)t slice:(NSUInteger)s level:(NSUInteger)l {}
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)t {}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)t {}
- (void)updateFence:(id<MTLFence>)f { [_cb fenceUpdated:(AnaFence *)f]; }
- (void)waitForFence:(id<MTLFence>)f { [_cb fenceWaited:(AnaFence *)f]; }
- (void)insertDebugSignpost:(NSString *)s {}
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
- (void)endEncoding
{
	if (_ended) return;
	_ended = YES;
	fullBarrier(_vk, [_cb vkcb]);
	[_cb encoderEnded];
}
@end

// ---- command buffer --------------------------------------------------------------------------------------

@implementation AnaCommandBuffer {
	NSMutableDictionary *_userDictionary;
	AnaCommandQueue *_queue;
	AnaVk *_vk;
	BOOL _retained;
	MTLCommandBufferErrorOption _errorOptions;
	std::atomic<int> _status;
	NSError *_error;
	VkCommandPool _pool;
	std::vector<AnaSegment> _segs;
	BOOL _needSegment;
	std::vector<AnaAlloc> _uploads;
	uint64_t _uploadUsed;
	std::vector<AnaMemRef> _keep;
	NSMutableArray *_objects;
	NSMutableSet *_noCopy;
	NSMutableArray *_scheduledHandlers, *_completedHandlers;
	std::mutex _hlock;
	dispatch_group_t _scheduledDone, _completedDone;
	BOOL _encoderOpen, _enqueued, _slotHeld;
	std::vector<std::pair<AnaFence *, uint64_t>> _fenceWaits;
	double _kStart, _kEnd, _gStart, _gEnd;
	VkCommandBuffer _prologue; // IOSurface uploads, before the first segment (R4.11.3)
	NSMutableArray<dispatch_block_t> *_onComplete;
	NSMutableSet *_writtenSurfaces;
	// a command buffer that writes IOSurface textures reports "scheduled" only once its GPU work is done and the
	// surfaces' pages hold it (R4.11.3 write-back): CoreDisplay and SkyLight present right after
	// commitAndWaitUntilSubmitted / waitUntilScheduled, and the display pipe reads the pages at once. Interim, until
	// IOSurfaces are zero-copy (spec 04 P2).
	BOOL _deferScheduled;
	BOOL _inRenderPass;
}
@synthesize inRenderPass = _inRenderPass;

- (instancetype)initWithQueue:(AnaCommandQueue *)q retained:(BOOL)retained errorOptions:(MTLCommandBufferErrorOption)eo
{
	if (!(self = [super initWithDevice:q.anaDevice]))
		return nil;
	_queue = q;
	_vk = q.anaDevice.vk;
	_retained = retained;
	_errorOptions = eo;
	_status = MTLCommandBufferStatusNotEnqueued;
	static std::atomic<uint64_t> tickets{0};
	_anaFenceTicket = ++tickets;
	_objects = [NSMutableArray array];
	_noCopy = [NSMutableSet set];
	_scheduledHandlers = [NSMutableArray array];
	_completedHandlers = [NSMutableArray array];
	_scheduledDone = dispatch_group_create();
	_completedDone = dispatch_group_create();
	dispatch_group_enter(_scheduledDone);
	dispatch_group_enter(_completedDone);
	_pool = _vk->takePool();
	_slotHeld = YES;
	_needSegment = YES;
	_kStart = hostTime();
	long live = ++gLiveCommandBuffers, made = ++gMadeCommandBuffers;
	if ((made & 255) == 0) // a leak of command buffers (and what they keep) shows here
		anaLog("command buffers: %ld made, %ld alive", made, live);
	return self;
}

static std::atomic<long> gLiveCommandBuffers{0}, gMadeCommandBuffers{0};

- (void)dealloc
{
	--gLiveCommandBuffers;
	if (_slotHeld) // never committed: its place in the queue's count is free again
		[_queue releaseSlot];
	for (auto &u : _uploads)
		_vk->giveUpload(u);
	if (_pool)
		_vk->givePool(_pool);
}

- (id<MTLCommandQueue>)commandQueue { return _queue; }
- (BOOL)retainedReferences { return _retained; }
- (MTLCommandBufferErrorOption)errorOptions { return _errorOptions; }
- (MTLCommandBufferStatus)status { return (MTLCommandBufferStatus)_status.load(); }
- (NSError *)error { return _error; }
- (id<MTLLogContainer>)logs { return nil; }
- (CFTimeInterval)kernelStartTime { return _kStart; }
- (CFTimeInterval)kernelEndTime { return _kEnd; }
- (CFTimeInterval)GPUStartTime { return _gStart; }
- (CFTimeInterval)GPUEndTime { return _gEnd; }

- (VkCommandBuffer)vkcb
{
	if (_needSegment) {
		AnaSegment s;
		VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ai.commandPool = _pool;
		ai.commandBufferCount = 1;
		{ VkResult result = _vk->vkAllocateCommandBuffers(_vk->dev, &ai, &s.cb); if(result!=VK_SUCCESS){ fprintf(stderr,"Compare13: vkAllocateCommandBuffers failed %d\n",(int)result); fflush(stderr); _Exit(73); } }
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		{ VkResult result = _vk->vkBeginCommandBuffer(s.cb, &bi); if(result!=VK_SUCCESS){ fprintf(stderr,"Compare13: vkBeginCommandBuffer failed %d\n",(int)result); fflush(stderr); _Exit(73); } }
		fullBarrier(_vk, s.cb); // after everything submitted before (R4.6.26)
		if (!_segs.empty() && _segs.back().cb == VK_NULL_HANDLE) {
			// a segment that only carried waits/signals takes the command buffer
			_segs.back().cb = s.cb;
		} else
			_segs.push_back(s);
		_needSegment = NO;
	}
	return _segs.back().cb;
}

- (void)endSegment
{
	if (!_segs.empty() && _segs.back().cb && !_needSegment) {
		fullBarrier(_vk, _segs.back().cb, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
		_vk->vkEndCommandBuffer(_segs.back().cb);
	}
	_needSegment = YES;
}

- (uint64_t)upload:(const void *)data length:(size_t)n { return [self upload:data length:n buffer:nullptr offset:nullptr]; }

- (void)onComplete:(dispatch_block_t)block
{
	if (!_onComplete) _onComplete = [NSMutableArray array];
	[_onComplete addObject:block];
}

- (VkCommandBuffer)prologueCb
{
	if (!_prologue) {
		VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ai.commandPool = _pool;
		ai.commandBufferCount = 1;
		{ VkResult result = _vk->vkAllocateCommandBuffers(_vk->dev, &ai, &_prologue); if(result!=VK_SUCCESS){ fprintf(stderr,"Compare13: vkAllocateCommandBuffers failed %d\n",(int)result); fflush(stderr); _Exit(73); } }
		VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		{ VkResult result = _vk->vkBeginCommandBuffer(_prologue, &bi); if(result!=VK_SUCCESS){ fprintf(stderr,"Compare13: vkBeginCommandBuffer failed %d\n",(int)result); fflush(stderr); _Exit(73); } }
		fullBarrier(_vk, _prologue);
	}
	return _prologue;
}

- (void)useTexture:(AnaTexture *)t
{
	if (!t.hasSurface)
		return;
	[self keepObject:t];
	[self prologueCb];
	__unsafe_unretained AnaCommandBuffer *me = self;
	[t uploadSurfaceIn:_prologue staging:^uint8_t *(size_t n, VkBuffer *vb, uint64_t *off) {
		uint64_t a = [me upload:nullptr length:n buffer:vb offset:off];
		return a ? (uint8_t *)[me uploadPointerFor:a] : nullptr;
	}];
}

- (void)dumpTexture:(AnaTexture *)t tag:(NSString *)tagStr
{
	if (!t.img || t.img->samples != 1) return;
	MTLPixelFormat pf = t.pixelFormat;
	uint32_t bpp = pf == MTLPixelFormatRGBA16Float ? 8 : 4;
	if (pf != MTLPixelFormatBGRA8Unorm && pf != MTLPixelFormatRGBA8Unorm && pf != MTLPixelFormatBGRA8Unorm_sRGB &&
	    pf != MTLPixelFormatRGBA8Unorm_sRGB && pf != MTLPixelFormatRGBA16Float)
		return;
	uint32_t w = (uint32_t)t.width, h = (uint32_t)t.height;
	VkBuffer vb;
	uint64_t off = 0;
	uint64_t a = [self upload:nullptr length:(size_t)w * h * bpp buffer:&vb offset:&off];
	if (!a) return;
	void *p = [self uploadPointerFor:a];
	VkBufferImageCopy c{};
	c.bufferOffset = off;
	c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	c.imageExtent = {w, h, 1};
	_vk->vkCmdCopyImageToBuffer([self vkcb], t.img->image, VK_IMAGE_LAYOUT_GENERAL, vb, 1, &c);
	fullBarrier(_vk, [self vkcb], VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
	static std::atomic<int> seq{0};
	int n = ++seq;
	if (n > 400) return;
	std::string desc = std::string(anaTexDesc(t)) + " pipes:" + tagStr.UTF8String;
	[self onComplete:^{
		mkdir("/var/tmp/anadump", 0777);
		char path[256];
		snprintf(path, sizeof path, "/var/tmp/anadump/%s-%04d-%ux%u-f%lu", getprogname(), n, w, h, (unsigned long)pf);
		std::string base = path;
		FILE *fc = fopen((base + ".ppm").c_str(), "wb"), *fa = fopen((base + ".alpha.pgm").c_str(), "wb");
		if (fc && fa) {
			fprintf(fc, "P6\n%u %u\n255\n", w, h);
			fprintf(fa, "P5\n%u %u\n255\n", w, h);
			for (uint32_t i = 0; i < w * h; i++) {
				float v[4];
				if (bpp == 8)
					for (int k = 0; k < 4; k++) v[k] = (float)((const __fp16 *)p)[i * 4 + k];
				else
					for (int k = 0; k < 4; k++) v[k] = ((const uint8_t *)p)[i * 4 + k] / 255.f;
				bool bgr = pf == MTLPixelFormatBGRA8Unorm || pf == MTLPixelFormatBGRA8Unorm_sRGB;
				uint8_t rgb[3];
				for (int k = 0; k < 3; k++) {
					float x = v[bgr ? 2 - k : k];
					rgb[k] = (uint8_t)(x < 0 ? 0 : x > 1 ? 255 : x * 255 + 0.5f);
				}
				uint8_t al = (uint8_t)(v[3] < 0 ? 0 : v[3] > 1 ? 255 : v[3] * 255 + 0.5f);
				fwrite(rgb, 1, 3, fc);
				fwrite(&al, 1, 1, fa);
			}
			anaLog("dump %s: %s", path, desc.c_str());
		}
		if (fc) fclose(fc);
		if (fa) fclose(fa);
	}];
}

- (void)wroteTexture:(AnaTexture *)t
{
	if (!t.hasSurface)
		return;
	if (!_writtenSurfaces) _writtenSurfaces = [NSMutableSet set];
	if ([_writtenSurfaces containsObject:t])
		return; // one read-back per texture, at the end of the last encoder (below) would do; keep it simple
	[_writtenSurfaces addObject:t];
	[self keepObject:t];
}

- (void *)uploadPointerFor:(uint64_t)addr
{
	for (auto &u : _uploads)
		if (addr >= u.addr && addr < u.addr + u.size)
			return (uint8_t *)u.map + (addr - u.addr);
	return nullptr;
}

- (uint64_t)upload:(const void *)data length:(size_t)n buffer:(VkBuffer *)vb offset:(uint64_t *)off
{
	size_t at = (_uploadUsed + 255) & ~(size_t)255;
	if (_uploads.empty() || at + n > _uploads.back().size) {
		AnaAlloc a;
		if (!(n <= AnaVk::kUploadBlock ? _vk->takeUpload(a) : _vk->alloc(n, true, a))) {
			anaLog("upload of %zu bytes: out of memory", n);
			return 0;
		}
		_uploads.push_back(a);
		at = 0;
	}
	if (data) // nullptr: reserved, the caller writes (uploadPointerFor:)
		memcpy((uint8_t *)_uploads.back().map + at, data, n);
	_uploadUsed = at + n;
	if (vb) *vb = _uploads.back().buf;
	if (off) *off = at;
	return _uploads.back().addr + at;
}

- (void)keepBuffer:(AnaBuffer *)b
{
	if ([b takeNeedsZero]) // a new Private buffer: zero before any segment of this command buffer (R4.3.6)
		_vk->vkCmdFillBuffer([self prologueCb], b.mem->a.buf, 0, VK_WHOLE_SIZE, 0);
	_keep.push_back(b.mem); // the Vulkan memory lives until completion, even unretained (R4.6.2)
	if (b.clientBytes)
		[_noCopy addObject:b];
	if (_retained)
		[_objects addObject:b];
}
- (void)keepObject:(id)o
{
	if (o && _retained) [_objects addObject:o];
}
- (void)encoderEnded { _encoderOpen = NO; }

- (void)fenceUpdated:(AnaFence *)f
{
	[self keepObject:f];
	[f noteUpdate:self.anaFenceTicket];
}
- (void)fenceWaited:(AnaFence *)f
{
	[self keepObject:f];
	uint64_t t = f.lastUpdate;
	if (t && t != self.anaFenceTicket)
		_fenceWaits.push_back({f, t});
}

- (BOOL)canEncode:(const char *)what
{
	if (_status.load() != MTLCommandBufferStatusNotEnqueued && _status.load() != MTLCommandBufferStatusEnqueued) {
		anaLog("%s on a committed command buffer", what);
		return NO;
	}
	if (_encoderOpen) {
		anaLog("%s while another encoder is open", what);
		return NO;
	}
	return YES;
}

- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)t
{
	if (![self canEncode:"computeCommandEncoder"]) return nil;
	_encoderOpen = YES;
	[self vkcb];
	return [[AnaComputeEncoder alloc] initWithCommandBuffer:self dispatchType:t];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder { return [self computeCommandEncoderWithDispatchType:MTLDispatchTypeSerial]; }
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)d
{
	return [self computeCommandEncoderWithDispatchType:d.dispatchType];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder
{
	if (![self canEncode:"blitCommandEncoder"]) return nil;
	_encoderOpen = YES;
	[self vkcb];
	return [[AnaBlitEncoder alloc] initWithCommandBuffer:self];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)d { return [self blitCommandEncoder]; }
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d
{
	if (gTraceRes) {
		anaTraceRes("render pass color0 %s load %lu store %lu", anaTexDesc(d.colorAttachments[0].texture),
		            (unsigned long)d.colorAttachments[0].loadAction, (unsigned long)d.colorAttachments[0].storeAction);
		for (NSUInteger i = 1; i < 8; i++)
			if (d.colorAttachments[i].texture)
				anaTraceRes("  color%lu %s load %lu store %lu", (unsigned long)i, anaTexDesc(d.colorAttachments[i].texture),
				            (unsigned long)d.colorAttachments[i].loadAction, (unsigned long)d.colorAttachments[i].storeAction);
		if (d.depthAttachment.texture)
			anaTraceRes("  depth %s load %lu store %lu clear %g", anaTexDesc(d.depthAttachment.texture),
			            (unsigned long)d.depthAttachment.loadAction, (unsigned long)d.depthAttachment.storeAction, d.depthAttachment.clearDepth);
		if (d.stencilAttachment.texture)
			anaTraceRes("  stencil %s load %lu store %lu clear %u", anaTexDesc(d.stencilAttachment.texture),
			            (unsigned long)d.stencilAttachment.loadAction, (unsigned long)d.stencilAttachment.storeAction, d.stencilAttachment.clearStencil);
	}
	if (![self canEncode:"renderCommandEncoder"]) return nil;
	id<MTLRenderCommandEncoder> e = anaRenderEncoder(self, d);
	if (e)
		_encoderOpen = YES;
	return e;
}

// CoreAnimation reads the drawable's surface when it is presented: present after completion (our write-back has
// run by then), not at scheduling (R4.12.1)
- (void)presentDrawable:(id<MTLDrawable>)drawable
{
	if (!drawable) return;
	[self addCompletedHandler:^(id<MTLCommandBuffer> cb) { [drawable present]; }];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)t
{
	if (!drawable) return;
	[self addCompletedHandler:^(id<MTLCommandBuffer> cb) { [drawable presentAtTime:t]; }];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)d
{
	if (!drawable) return;
	[self addCompletedHandler:^(id<MTLCommandBuffer> cb) { [drawable presentAfterMinimumDuration:d]; }];
}
- (id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d { return nil; }
- (id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder { return nil; }
- (id<MTLAccelerationStructureCommandEncoder>)accelerationStructureCommandEncoder { return nil; }
- (void)pushDebugGroup:(NSString *)s {}
- (void)popDebugGroup {}
- (void)useResidencySet:(id<MTLResidencySet>)s { [self keepObject:s]; }
- (void)useResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)s count:(NSUInteger)n {}

- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value
{
	if (![self canEncode:"encodeSignalEvent"]) return;
	[self vkcb];
	_segs.back().signalsAfter.push_back({(AnaSharedEvent *)event, value});
	[self keepObject:event];
	[self endSegment]; // the value is published when the work before it completes (R4.10.26)
}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value
{
	if (![self canEncode:"encodeWaitForEvent"]) return;
	[self endSegment];
	AnaSegment s; // carries the wait; the next encoder's commands go into it
	s.waitsBefore.push_back({(AnaSharedEvent *)event, value});
	_segs.push_back(s);
	[self keepObject:event];
}

- (void)addScheduledHandler:(MTLCommandBufferHandler)block
{
	if (gTraceRes) anaTraceRes("cb %p addScheduledHandler (writes %lu surfaces)", (__bridge void *)self, (unsigned long)_writtenSurfaces.count);
	std::lock_guard<std::mutex> g(_hlock);
	if (_status.load() >= MTLCommandBufferStatusScheduled) {
		dispatch_async(_queue.schedQ, ^{ block(self); }); // late: run soon (R4.6.14)
		return;
	}
	[_scheduledHandlers addObject:[block copy]];
}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block
{
	if (gTraceRes) anaTraceRes("cb %p addCompletedHandler (writes %lu surfaces)", (__bridge void *)self, (unsigned long)_writtenSurfaces.count);
	std::lock_guard<std::mutex> g(_hlock);
	if (_status.load() >= MTLCommandBufferStatusCompleted) {
		dispatch_async(_queue.handlerQ, ^{ block(self); });
		return;
	}
	[_completedHandlers addObject:[block copy]];
}

- (void)enqueue
{
	if (_enqueued) return;
	_enqueued = YES;
	self.seq = [_queue enqueueSeq];
	_status = MTLCommandBufferStatusEnqueued;
}

- (void)commit
{
	if (_status.load() > MTLCommandBufferStatusEnqueued) {
		anaLog("commit of a command buffer that is already committed");
		return;
	}
	if (_encoderOpen)
		anaLog("commit with an open encoder");
	[self enqueue];
	if (_writtenSurfaces.count) {
		VkCommandBuffer cb = [self vkcb];
		fullBarrier(_vk, cb);
		for (AnaTexture *t in _writtenSurfaces) {
			dispatch_block_t back = [t readbackSurfaceIn:cb];
			if (back) [self onComplete:back];
		}
	}
	if (_prologue) {
		fullBarrier(_vk, _prologue);
		_vk->vkEndCommandBuffer(_prologue);
	}
	[self endSegment];
	_kEnd = hostTime();
	_status = MTLCommandBufferStatusCommitted;
	[_queue committed:self];
}

// on the queue's submission queue, in enqueue order
- (void)submitOnQueue
{
	for (auto &w : _fenceWaits) // the fence's updater, maybe on another queue, goes to the GPU first
		if (![w.first waitSubmitted:w.second timeoutMS:10000])
			anaLog("waitForFence: the update was not submitted within 10 s; going on");
	for (AnaBuffer *b in _noCopy) // the client's pages go in at commit (R4.3.10)
		memcpy(b.mem->a.map, b.clientBytes, b.length);
	bool failed = false;
	bool first = true;
	if (_prologue && !_vk->submit(_prologue)) // IOSurface uploads, ordered before the segments by the queue
		failed = true;
	// test hook for RT-1-41 (device loss surfacing) without faulting a real GPU: a command buffer labelled as
	// ANATHEMA_METAL_TEST_LOSE says reports the device lost at its submission
	static const char *loseLabel = getenv("ANATHEMA_METAL_TEST_LOSE");
	if (loseLabel && self.label && !strcmp(self.label.UTF8String, loseLabel)) {
		anaLog("test hook: command buffer '%s' reports the device lost", loseLabel);
		_vk->lost = true;
	}
	// the same for a slow GPU: a command buffer label in ANATHEMA_METAL_TEST_STALL=<label>:<seconds>; or in any process, WindowServer too, the
	// plist's TestStallAfter = <n> (the n-th command buffer that writes a surface) and TestStallSeconds
	static const std::pair<std::string, double> stallLabel = [] {
		std::string e = getenv("ANATHEMA_METAL_TEST_STALL") ?: "";
		size_t c = e.rfind(':');
		return c == std::string::npos ? std::make_pair(std::string(), 0.0) : std::make_pair(e.substr(0, c), atof(e.c_str() + c + 1));
	}();
	static const std::pair<long, double> stallPlist = [] {
		NSDictionary *pl = [NSDictionary dictionaryWithContentsOfFile:@"/Library/Preferences/net.summyt.anathema.metal.plist"];
		id p = pl[@"TestStallProcess"], a = pl[@"TestStallAfter"], s = pl[@"TestStallSeconds"];
		bool mine = [p isKindOfClass:[NSString class]] && !strcmp([p UTF8String], getprogname());
		return mine && [a isKindOfClass:[NSNumber class]] && [s isKindOfClass:[NSNumber class]] ? std::make_pair([a longValue], [s doubleValue])
		                                                                                           : std::make_pair(0L, 0.0);
	}();
	static std::atomic<long> surfaceWriters{0};
	if (stallLabel.second > 0 && self.label && stallLabel.first == self.label.UTF8String)
		_vk->testStall(stallLabel.second);
	else if (stallPlist.first && _writtenSurfaces.count && ++surfaceWriters == stallPlist.first)
		_vk->testStall(stallPlist.second);
	for (auto &s : _segs) {
		for (auto &w : s.waitsBefore)
			[w.first waitFor:w.second timeoutMS:UINT64_MAX]; // host-side wait (R4.10.21)
		s.value = _vk->submit(s.cb);
		if (!s.value) {
			failed = true;
			break;
		}
		if (first) {
			[AnaFence submitted:self.anaFenceTicket];
			first = false;
		}
	}
	if (first)
		[AnaFence submitted:self.anaFenceTicket];
	_gStart = hostTime();
	{
		std::lock_guard<std::mutex> g(_hlock);
		_deferScheduled = _writtenSurfaces.count > 0;
		if (!failed && !_deferScheduled)
			_status = MTLCommandBufferStatusScheduled;
	}
	if (!_deferScheduled)
		[self runScheduledHandlersAsync:YES];
	dispatch_async(_queue.doneQ, ^{ [self complete:failed]; });
}

// the scheduled handlers (on the queue's scheduled queue), then _scheduledDone; async at submission, or synchronously
// from complete: for a command buffer whose "scheduled" waits for its IOSurface write-back
- (void)runScheduledHandlersAsync:(BOOL)async
{
	NSArray *sched;
	{
		std::lock_guard<std::mutex> g(_hlock);
		sched = [_scheduledHandlers copy];
		[_scheduledHandlers removeAllObjects];
	}
	dispatch_block_t run = ^{
		for (MTLCommandBufferHandler h in sched)
			h(self);
		dispatch_group_leave(self->_scheduledDone);
	};
	if (async)
		dispatch_async(_queue.schedQ, run);
	else
		dispatch_sync(_queue.schedQ, run);
}

// on the queue's completion queue, in commit order
- (void)complete:(bool)failed
{
	bool timedOut = false;
	// The watchdog (R4.14.3) ends this command buffer alone: the GPU may only be slow, and what comes after it works
	// again once it is through (before, one 10 s stall in WindowServer cost the display for good). A frame for an
	// IOSurface gets longer: until it is there the client keeps showing the last one, which beats an empty one.
	uint64_t limit = _vk->watchdogNs;
	if (_deferScheduled && limit < UINT64_MAX / 6)
		limit *= 6;
	for (auto &s : _segs) {
		if (failed || !s.value)
			break;
		AnaVk::Waited w = _vk->waitProgress(s.value, limit);
		if (w != AnaVk::Waited::Done) {
			if (w == AnaVk::Waited::Stuck) {
				anaLog("watchdog: no GPU progress for %llu ms: this command buffer ends with a timeout, its memory is kept until the GPU is done",
				       (unsigned long long)(limit / 1000000));
				timedOut = true;
			}
			failed = true;
			break;
		}
		for (auto &sig : s.signalsAfter)
			[sig.first raiseTo:sig.second];
	}
	_gEnd = hostTime();
	{ // the slowest command buffer of the process so far, with where its time went
		static std::atomic<uint32_t> slowest{100};
		uint32_t ms = (uint32_t)((_gEnd - _kEnd) * 1000), was = slowest;
		while (ms > was && !slowest.compare_exchange_weak(was, ms)) {}
		if (ms > was)
			anaLog("slowest command buffer so far: %u ms from commit to done (encoding %.0f ms, until submitted %.0f ms, then %.0f ms%s)", ms,
			       (_kEnd - _kStart) * 1000, (_gStart - _kEnd) * 1000, (_gEnd - _gStart) * 1000, _vk->compiling ? ", compiles running" : "");
	}
	if (failed || _vk->lost) {
		_error = timedOut ? anaError(MTLCommandBufferErrorDomain, MTLCommandBufferErrorTimeout, @"the command buffer did not complete in time")
		                  : anaError(MTLCommandBufferErrorDomain, MTLCommandBufferErrorInternal, @"the Vulkan device was lost or the submission failed");
		for (auto &s : _segs) // waiters on its events must not hang (R4.14.2)
			for (auto &sig : s.signalsAfter)
				[sig.first raiseTo:sig.second];
	}
	for (AnaBuffer *b in _noCopy)
		memcpy(b.clientBytes, b.mem->a.map, b.length);
	if (!failed)
		for (dispatch_block_t blk in _onComplete) // IOSurface write-back before anyone is told (R4.11.3)
			blk();
	if (_deferScheduled) { // now the surfaces hold the frame: scheduled (see _deferScheduled)
		{
			std::lock_guard<std::mutex> g(_hlock);
			_status = MTLCommandBufferStatusScheduled;
		}
		if (gTraceRes) anaTraceRes("cb %p scheduled after its IOSurface write-back (%lu surfaces)", (__bridge void *)self,
		                           (unsigned long)_writtenSurfaces.count);
		[self runScheduledHandlersAsync:NO];
	}
	dispatch_group_wait(_scheduledDone, DISPATCH_TIME_FOREVER); // scheduled handlers first (R4.6.21)
	NSArray *done;
	{
		std::lock_guard<std::mutex> g(_hlock);
		_status = _error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
		done = [_completedHandlers copy];
		[_completedHandlers removeAllObjects];
	}
	// the handlers on their own serial queue: the next command buffer's GPU wait can start meanwhile
	dispatch_async(_queue.handlerQ, ^{
		for (MTLCommandBufferHandler h in done)
			h(self);
		if (timedOut) { // the GPU still uses all of it: let go (and recycle the pool, in dealloc) when it is through
			uint64_t last = 0;
			for (auto &s : self->_segs) last = std::max(last, s.value);
			std::thread([self, last] {
				while (self->_vk->waitProgress(last, 60ull * 1000000000) == AnaVk::Waited::Stuck) {}
				anaLog("watchdog: the timed-out command buffer's work is over (%s)", self->_vk->lost ? "device lost" : "it finished late");
				self->_keep.clear();
				[self->_objects removeAllObjects];
			}).detach();
		} else {
			self->_keep.clear();
			[self->_objects removeAllObjects]; // retained objects live until completion, handlers included (R4.6.3)
		}
		dispatch_group_leave(self->_completedDone);
		self->_slotHeld = NO;
		[self->_queue releaseSlot];
	});
}

// SPI WindowServer/MPS use: a per-command-buffer dictionary, and commit that returns once the work is submitted
- (NSMutableDictionary *)userDictionary
{
	@synchronized(self) {
		if (!_userDictionary) _userDictionary = [NSMutableDictionary dictionary];
		return _userDictionary;
	}
}
- (void)commitAndWaitUntilSubmitted
{
	if (gTraceRes) anaTraceRes("cb %p commitAndWaitUntilSubmitted (writes %lu surfaces)", (__bridge void *)self, (unsigned long)_writtenSurfaces.count);
	[self commit];
	[self waitUntilScheduled];
}

- (void)waitUntilScheduled
{
	if (gTraceRes) anaTraceRes("cb %p waitUntilScheduled (writes %lu surfaces)", (__bridge void *)self, (unsigned long)_writtenSurfaces.count);
	if (_status.load() == MTLCommandBufferStatusNotEnqueued) {
		anaLog("waitUntilScheduled on a command buffer that was never committed");
		return;
	}
	dispatch_group_wait(_scheduledDone, DISPATCH_TIME_FOREVER);
}
- (void)waitUntilCompleted
{
	if (gTraceRes) anaTraceRes("cb %p waitUntilCompleted (writes %lu surfaces)", (__bridge void *)self, (unsigned long)_writtenSurfaces.count);
	if (_status.load() == MTLCommandBufferStatusNotEnqueued) {
		anaLog("waitUntilCompleted on a command buffer that was never committed");
		return;
	}
	dispatch_group_wait(_completedDone, DISPATCH_TIME_FOREVER); // after the completed handlers (R4.6.22)
}
@end

// debug dumps: which render targets (plist DumpTargets: "all" or an array of "WxH")
bool anaDumpWanted(AnaTexture *t)
{
	static NSArray *want = [] {
		NSDictionary *pl = [NSDictionary dictionaryWithContentsOfFile:@"/Library/Preferences/net.summyt.anathema.metal.plist"];
		id v = pl[@"DumpTargets"];
		if (const char *e = getenv("ANATHEMA_METAL_DUMP")) v = @(e);
		return [v isKindOfClass:[NSArray class]] ? (NSArray *)v : [v isKindOfClass:[NSString class]] ? @[v] : @[];
	}();
	static NSArray *skip = [] { // DumpSkip: sizes left out of "all" (the menu bar's strips)
		NSDictionary *pl = [NSDictionary dictionaryWithContentsOfFile:@"/Library/Preferences/net.summyt.anathema.metal.plist"];
		return [pl[@"DumpSkip"] isKindOfClass:[NSArray class]] ? (NSArray *)pl[@"DumpSkip"] : @[];
	}();
	if (!t || !want.count) return false;
	if ([want containsObject:@"all"])
		return ![skip containsObject:[NSString stringWithFormat:@"%lux%lu", (unsigned long)t.width, (unsigned long)t.height]];
	return [want containsObject:[NSString stringWithFormat:@"%lux%lu", (unsigned long)t.width, (unsigned long)t.height]];
}

// ---- command queue ---------------------------------------------------------------------------------------

@implementation AnaCommandQueue {
	dispatch_queue_t _submitQ, _schedQ, _doneQ, _handlerQ;
	std::atomic<NSUInteger> _gpuPriority, _backgroundPriority;
	std::mutex _slotLock;
	std::condition_variable _slotCv;
	NSUInteger _slotsFree;
	std::mutex _lock;
	uint64_t _nextSeq, _nextSubmit;
	std::map<uint64_t, AnaCommandBuffer *> _ready;
}

- (instancetype)initWithDevice:(AnaDevice *)d maxCommandBufferCount:(NSUInteger)n
{
	if ((self = [super initWithDevice:d])) {
		_submitQ = dispatch_queue_create("net.summyt.anathema.metal.submit", DISPATCH_QUEUE_SERIAL);
		_schedQ = dispatch_queue_create("net.summyt.anathema.metal.scheduled", DISPATCH_QUEUE_SERIAL);
		_doneQ = dispatch_queue_create("net.summyt.anathema.metal.completed", DISPATCH_QUEUE_SERIAL);
		_handlerQ = dispatch_queue_create("net.summyt.anathema.metal.handlers", DISPATCH_QUEUE_SERIAL);
		_slotsFree = n;
	}
	return self;
}

- (dispatch_queue_t)schedQ { return _schedQ; }
- (dispatch_queue_t)doneQ { return _doneQ; }
- (dispatch_queue_t)handlerQ { return _handlerQ; }

// SPI CoreDisplay and WindowServer call right after newCommandQueue (gpu-cleanroom spec 03 step 1, 04 B4). Our serial
// queues keep the order; the client's queues only decide where (and at which QoS) they run.
- (void)setCompletionQueue:(dispatch_queue_t)q
{
	dispatch_queue_t t = q ?: dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0);
	dispatch_set_target_queue(_schedQ, t);
	dispatch_set_target_queue(_handlerQ, t);
}
- (void)setSubmissionQueue:(dispatch_queue_t)q { dispatch_set_target_queue(_submitQ, q ?: dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0)); }
// Vulkan fixes a queue's priority when the device is made (vk.mm: WindowServer's is high), so these are recorded and
// answered back; YES = accepted
- (BOOL)setGPUPriority:(NSUInteger)p
{
	_gpuPriority = p;
	static std::once_flag once;
	std::call_once(once, [&] { anaLog("setGPUPriority:%lu in %s (recorded; the Vulkan queue priority is per process)", (unsigned long)p, getprogname()); });
	return YES;
}
- (BOOL)setGPUPriority:(NSUInteger)p offset:(uint16_t)o { return [self setGPUPriority:p]; }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)p { _backgroundPriority = p; return YES; }
- (BOOL)setBackgroundGPUPriority:(NSUInteger)p offset:(uint16_t)o { _backgroundPriority = p; return YES; }
- (BOOL)_setGPUPriority:(NSUInteger)p backgroundPriority:(NSUInteger)b { _backgroundPriority = b; return [self setGPUPriority:p]; }
- (NSUInteger)getGPUPriority { return _gpuPriority; }
- (NSUInteger)getBackgroundGPUPriority { return _backgroundPriority; }
- (void)releaseSlot
{
	{
		std::lock_guard<std::mutex> g(_slotLock);
		_slotsFree++;
	}
	_slotCv.notify_one();
}
- (uint64_t)enqueueSeq
{
	std::lock_guard<std::mutex> g(_lock);
	return _nextSeq++;
}

- (void)committed:(AnaCommandBuffer *)cb
{
	{
		std::lock_guard<std::mutex> g(_lock);
		_ready[cb.seq] = cb;
	}
	dispatch_async(_submitQ, ^{
		// submit in enqueue order: a later command buffer waits for every earlier one to be committed (R4.6.10)
		for (;;) {
			AnaCommandBuffer *next = nil;
			{
				std::lock_guard<std::mutex> g(self->_lock);
				auto it = self->_ready.find(self->_nextSubmit);
				if (it == self->_ready.end())
					break;
				next = it->second;
				self->_ready.erase(it);
				self->_nextSubmit++;
			}
			[next submitOnQueue];
		}
	});
}

- (id<MTLCommandBuffer>)newBuffer:(BOOL)retained errorOptions:(MTLCommandBufferErrorOption)eo
{
	{ // back-pressure (R4.6.1): wait while n command buffers of this queue exist and have not completed
		std::unique_lock<std::mutex> g(_slotLock);
		_slotCv.wait(g, [&] { return _slotsFree > 0; });
		_slotsFree--;
	}
	return [[AnaCommandBuffer alloc] initWithQueue:self retained:retained errorOptions:eo];
}
- (id<MTLCommandBuffer>)commandBuffer { return [self newBuffer:YES errorOptions:MTLCommandBufferErrorOptionNone]; }
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences { return [self newBuffer:NO errorOptions:MTLCommandBufferErrorOptionNone]; }
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d
{
	return [self newBuffer:d.retainedReferences errorOptions:d.errorOptions];
}
- (void)insertDebugCaptureBoundary {}
- (void)addResidencySet:(id<MTLResidencySet>)s {}
- (void)addResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)s count:(NSUInteger)n {}
- (void)removeResidencySet:(id<MTLResidencySet>)s {}
- (void)removeResidencySets:(const id<MTLResidencySet> __unsafe_unretained *)s count:(NSUInteger)n {}
@end
