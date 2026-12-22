/*
	Copyright 2026 Edward Li

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#include "metal_presenter.h"
#include "gl_layer.h"
#define Rect AppleRect
#define RGBColor AppleRGBColor
#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#undef Rect
#undef RGBColor
#include "wsi/gl_context.h"
#import <OpenGL/CGLCurrent.h>
#import <OpenGL/CGLIOSurface.h>
#include "log/Log.h"

#include <SDL.h>
#include <SDL_syswm.h>

// Over the window's OpenGL view. The mouse goes through it to SDL's view.
@interface FlycastMetalView : NSView
@end

@implementation FlycastMetalView
- (BOOL)wantsUpdateLayer {
	return YES;
}
- (CALayer *)makeBackingLayer {
	return [CAMetalLayer layer];
}
- (NSView *)hitTest:(NSPoint)point {
	return nil;
}
@end

namespace pacing::gllayer
{

namespace
{

// A frame in memory both can use: OpenGL draws into it, Metal reads it
struct Image
{
	IOSurfaceRef surface = nullptr;
	GLuint texture = 0;
	GLuint framebuffer = 0;
	id<MTLTexture> metal = nil;

	bool create(id<MTLDevice> device, int width, int height);
	void release();
};

struct Layer
{
	NSView *view = nil;
	CAMetalLayer *layer = nil;
	id<MTLDevice> device = nil;
	id<MTLCommandQueue> queue = nil;
	Image images[3];
	int next = 0;
	int width = 0;
	int height = 0;
	MetalPresenter presenter;
};
Layer *gl;

void Image::release()
{
	if (framebuffer != 0)
		glDeleteFramebuffers(1, &framebuffer);
	if (texture != 0)
		glDeleteTextures(1, &texture);
	if (surface != nullptr)
		CFRelease(surface);
	*this = {};
}

bool Image::create(id<MTLDevice> device, int width, int height)
{
	NSDictionary *format = @{
		(id)kIOSurfaceWidth : @(width),
		(id)kIOSurfaceHeight : @(height),
		(id)kIOSurfaceBytesPerElement : @4,
		(id)kIOSurfaceBytesPerRow : @(IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, (size_t)width * 4)),
		(id)kIOSurfacePixelFormat : @((uint32_t)'BGRA')
	};
	surface = IOSurfaceCreate((__bridge CFDictionaryRef)format);
	if (surface == nullptr)
		return false;
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_RECTANGLE, texture);
	const CGLError error = CGLTexImageIOSurface2D(CGLGetCurrentContext(), GL_TEXTURE_RECTANGLE, GL_RGBA, width, height,
			GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, surface, 0);
	glBindTexture(GL_TEXTURE_RECTANGLE, 0);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_RECTANGLE, texture, 0);
	const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
			width:width height:height mipmapped:NO];
	desc.usage = MTLTextureUsageShaderRead;
	desc.storageMode = device.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
	metal = [device newTextureWithDescriptor:desc iosurface:surface plane:0];
	return error == kCGLNoError && complete && metal != nil;
}

// The GPU that OpenGL draws on: some Intel Macs have two
id<MTLDevice> openGLDevice()
{
	const CGLContextObj context = CGLGetCurrentContext();
	GLint screen = 0, renderer = 0, count = 0;
	CGLRendererInfoObj info = nullptr;
	if (context != nullptr && CGLGetVirtualScreen(context, &screen) == kCGLNoError
			&& CGLDescribePixelFormat(CGLGetPixelFormat(context), screen, kCGLPFARendererID, &renderer) == kCGLNoError
			&& CGLQueryRendererInfo(0xffffffff, &info, &count) == kCGLNoError)
	{
		uint64_t gpu = 0;
		for (GLint i = 0; i < count && gpu == 0; i++)
		{
			GLint number = 0, low = 0, high = 0;
			CGLDescribeRenderer(info, i, kCGLRPRendererID, &number);
			if ((number & 0xffff00) != (renderer & 0xffff00))
				continue;
			CGLDescribeRenderer(info, i, kCGLRPRegistryIDLow, &low);
			CGLDescribeRenderer(info, i, kCGLRPRegistryIDHigh, &high);
			gpu = (uint64_t)(uint32_t)high << 32 | (uint32_t)low;
		}
		CGLDestroyRendererInfo(info);
		for (id<MTLDevice> device in MTLCopyAllDevices())
			if (gpu != 0 && device.registryID == gpu)
				return device;
	}
	return MTLCreateSystemDefaultDevice();
}

}

bool active() {
	return gl != nullptr;
}

bool init(SDL_Window *window)
{
	SDL_SysWMinfo info;
	SDL_VERSION(&info.version);
	if (gl != nullptr || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_COCOA)
		return false;
	id<MTLDevice> device = openGLDevice();
	if (device == nil)
		return false;
	NSWindow *nswindow = info.info.cocoa.window;
	FlycastMetalView *view = [[FlycastMetalView alloc] initWithFrame:nswindow.contentView.bounds];
	view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
	view.wantsLayer = YES;
	CAMetalLayer *layer = (CAMetalLayer *)view.layer;
	layer.device = device;
	layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
	layer.framebufferOnly = NO;
	layer.maximumDrawableCount = 3;
	layer.opaque = YES;
	layer.contentsScale = nswindow.backingScaleFactor;
	CGColorSpaceRef colorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	layer.colorspace = colorSpace;
	CGColorSpaceRelease(colorSpace);
	[nswindow.contentView addSubview:view];
	gl = new Layer();
	gl->view = view;
	gl->layer = layer;
	gl->device = device;
	gl->queue = [device newCommandQueue];
	INFO_LOG(RENDERER, "OpenGL shows its frames through a Metal layer (%s)", device.name.UTF8String);
	return true;
}

void term()
{
	if (gl == nullptr)
		return;
	for (Image& image : gl->images)
		image.release();
	[gl->view removeFromSuperview];
	delete gl;
	gl = nullptr;
}

bool present(int width, int height, bool fullscreen, bool sync)
{
	if (gl == nullptr || width <= 0 || height <= 0)
		return false;
	@autoreleasepool
	{
		if (width != gl->width || height != gl->height)
		{
			for (Image& image : gl->images)
			{
				image.release();
				if (!image.create(gl->device, width, height))
					WARN_LOG(RENDERER, "OpenGL's Metal layer: can't create an image");
			}
			gl->width = width;
			gl->height = height;
			gl->layer.drawableSize = CGSizeMake(width, height);
			gl->presenter.reset();
			return false;
		}
		if (gl->layer.displaySyncEnabled != sync)
			gl->layer.displaySyncEnabled = sync;
		gl->next = (gl->next + 1) % std::size(gl->images);
		const Image& image = gl->images[gl->next];
		const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
		if (scissor)
			glDisable(GL_SCISSOR_TEST);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, image.framebuffer);
		// OpenGL's first row is the bottom one, Metal's the top one
		glBlitFramebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (scissor)
			glEnable(GL_SCISSOR_TEST);
		// Metal's commands below run after these
		glFlush();
		id<CAMetalDrawable> drawable = [gl->layer nextDrawable];
		if (drawable == nil || image.metal == nil
				|| drawable.texture.width != image.metal.width || drawable.texture.height != image.metal.height)
			return true;
		id<MTLCommandBuffer> buffer = [gl->queue commandBuffer];
		buffer.label = @"Present OpenGL Frame";
		id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
		[blit copyFromTexture:image.metal toTexture:drawable.texture];
		[blit endEncoding];
		gl->presenter.present(buffer, drawable, fullscreen);
		[buffer commit];
		gl->presenter.committed(gl->queue);
	}
	return true;
}

bool repeat() {
	return gl != nullptr && gl->presenter.repeat(gl->layer, gl->queue);
}

}
