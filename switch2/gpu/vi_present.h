// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <switch.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_vi.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace band3::gpu {

// The VI2 layer has a single producer. Close libounce's framebuffer before
// opening Vulkan, and keep this swapchain for both game and CPU-drawn frames.
class ViPresent {
    static constexpr uint32_t width=1280, height=720;
    static constexpr VkFormat format=VK_FORMAT_R8G8B8A8_UNORM;
    static constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    static constexpr VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    static constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;
    static constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    static constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    static constexpr uint64_t timeout=3000000000ULL;
    struct Scratch {
        VkImage image{};
        VkDeviceMemory memory{};
    };
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkSurfaceKHR surface{};
    VkSwapchainKHR chain{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkSemaphore acquired{};
    std::vector<VkImage> images;
    // A submission fence does not prove that presentation consumed its wait
    // semaphore. Reacquiring that swapchain image does.
    std::vector<VkSemaphore> ready;
    VkBuffer upload{};
    VkDeviceMemory uploadMemory{};
    void* mapped{};
    bool coherent{},transferPending{},transferTimedOut{};
    Scratch half{}, full{};
    VkFilter filter{VK_FILTER_NEAREST};

    static void require(VkResult result,const char* op){
        if(result!=VK_SUCCESS)
            throw std::runtime_error(std::string(op)+" returned "+std::to_string(int(result)));
    }
    static VkRect2D validate(VkRect2D rect){
        if(!rect.extent.width && !rect.extent.height)return {{0,0},{width,height}};
        if(!rect.extent.width || !rect.extent.height || rect.extent.width>width ||
           rect.extent.height>height || rect.offset.x<0 || rect.offset.y<0 ||
           uint32_t(rect.offset.x)>width-rect.extent.width ||
           uint32_t(rect.offset.y)>height-rect.extent.height)
            throw std::runtime_error("Invalid VI2 destination rectangle");
        return rect;
    }
    void createChain(){
        VkSurfaceCapabilitiesKHR caps{};
        require(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&caps),"VI2 capabilities");
        if(!(caps.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
           !(caps.supportedCompositeAlpha&VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ||
           width<caps.minImageExtent.width || width>caps.maxImageExtent.width ||
           height<caps.minImageExtent.height || height>caps.maxImageExtent.height ||
           (caps.currentExtent.width!=UINT32_MAX &&
              (caps.currentExtent.width!=width || caps.currentExtent.height!=height)))
            throw std::runtime_error("VI2 does not support 720p transfer presentation");
        uint32_t count=0;
        require(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,nullptr),"VI2 format count");
        std::vector<VkSurfaceFormatKHR> formats(count);
        require(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,formats.data()),"VI2 formats");
        if(std::none_of(formats.begin(),formats.end(),[](auto f){
            return (f.format==format || f.format==VK_FORMAT_UNDEFINED) &&
                   f.colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        }))throw std::runtime_error("VI2 does not support RGBA8");
        VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        ci.surface=surface;
        ci.minImageCount=std::max(caps.minImageCount,3u);
        if(caps.maxImageCount)ci.minImageCount=std::min(caps.maxImageCount,ci.minImageCount);
        ci.imageFormat=format;
        ci.imageColorSpace=VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        ci.imageExtent={width,height};
        ci.imageArrayLayers=1;
        ci.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE;
        ci.preTransform=caps.currentTransform;
        ci.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        ci.presentMode=VK_PRESENT_MODE_FIFO_KHR;
        ci.clipped=VK_TRUE;
        require(vkCreateSwapchainKHR(device,&ci,nullptr,&chain),"vkCreateSwapchainKHR FIFO");
        require(vkGetSwapchainImagesKHR(device,chain,&count,nullptr),"VI2 image count");
        if(!count)throw std::runtime_error("Empty VI2 swapchain");
        images.resize(count);
        require(vkGetSwapchainImagesKHR(device,chain,&count,images.data()),"VI2 images");
        ready.resize(count);
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for(auto& s:ready)
            require(vkCreateSemaphore(device,&sem,nullptr,&s),"VI2 present semaphore");
    }
    void destroyChain() noexcept {
        for(auto s:ready)if(s)vkDestroySemaphore(device,s,nullptr);
        ready.clear();
        images.clear();
        if(chain)vkDestroySwapchainKHR(device,chain,nullptr);
        chain={};
    }
    void allocate(const VkMemoryRequirements& req,VkDeviceMemory& memory,bool host){
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(physical,&props);
        uint32_t type=UINT32_MAX;
        for(uint32_t i=0;i<props.memoryTypeCount;++i){
            if(!(req.memoryTypeBits&(1u<<i)))continue;
            auto flags=props.memoryTypes[i].propertyFlags;
            if(host && !(flags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))continue;
            type=i;
            if(flags&(host?VK_MEMORY_PROPERTY_HOST_COHERENT_BIT:VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))break;
        }
        if(type==UINT32_MAX)throw std::runtime_error("No VI2 transfer memory type");
        if(host)coherent=(props.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize=req.size;
        ai.memoryTypeIndex=type;
        require(vkAllocateMemory(device,&ai,nullptr,&memory),"VI2 transfer memory");
    }
    void stage(const uint32_t* pixels,uint32_t w,uint32_t h){
        if(!upload){
            VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bi.size=width*height*sizeof(uint32_t);
            bi.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            require(vkCreateBuffer(device,&bi,nullptr,&upload),"VI2 upload buffer");
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(device,upload,&req);
            allocate(req,uploadMemory,true);
            require(vkBindBufferMemory(device,upload,uploadMemory,0),"VI2 bind upload");
            require(vkMapMemory(device,uploadMemory,0,VK_WHOLE_SIZE,0,&mapped),"VI2 map upload");
        }
        std::memcpy(mapped,pixels,w*h*sizeof(uint32_t));
        if(!coherent){
            VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            r.memory=uploadMemory;
            r.size=VK_WHOLE_SIZE;
            require(vkFlushMappedMemoryRanges(device,1,&r),"VI2 flush upload");
        }
    }
    VkImage scratch(uint32_t w,uint32_t h){
        auto& s=w==width?full:half;
        if(!s.image){
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ci.imageType=VK_IMAGE_TYPE_2D;
            ci.format=format;
            ci.extent={w,h,1};
            ci.mipLevels=ci.arrayLayers=1;
            ci.samples=VK_SAMPLE_COUNT_1_BIT;
            ci.tiling=VK_IMAGE_TILING_OPTIMAL;
            ci.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            require(vkCreateImage(device,&ci,nullptr,&s.image),"VI2 scale image");
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device,s.image,&req);
            allocate(req,s.memory,false);
            require(vkBindImageMemory(device,s.image,s.memory,0),"VI2 bind scale image");
        }
        return s.image;
    }
    void barrier(VkImage image,VkImageLayout from,VkImageLayout to){
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=image;
        b.subresourceRange=range;
        b.oldLayout=from;
        b.newLayout=to;
        if(from==dst)b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        if(to==dst)b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        if(to==src)b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        // Also finish reading the shared game target before it can be
        // overwritten by a subsequent submission on this same queue.
        auto next=to==VK_IMAGE_LAYOUT_PRESENT_SRC_KHR?VK_PIPELINE_STAGE_ALL_COMMANDS_BIT:transfer;
        vkCmdPipelineBarrier(cmd,transfer,next,0,0,nullptr,0,nullptr,1,&b);
    }
    void record(VkImage out,VkImage game,uint32_t w,uint32_t h,VkRect2D rect){
        bool scaled=w!=rect.extent.width || h!=rect.extent.height;
        VkImage source=game;
        if(!source && scaled)source=scratch(w,h);
        require(vkResetCommandPool(device,pool,0),"VI2 reset pool");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        require(vkBeginCommandBuffer(cmd,&begin),"VI2 begin");
        barrier(out,VK_IMAGE_LAYOUT_UNDEFINED,dst);
        if(rect.extent.width!=width || rect.extent.height!=height){
            VkClearColorValue black{};
            black.float32[3]=1;
            vkCmdClearColorImage(cmd,out,dst,&black,1,&range);
            barrier(out,dst,dst);
        }
        VkOffset3D offset{rect.offset.x,rect.offset.y,0};
        if(!game){
            VkBufferImageCopy region{};
            region.imageSubresource=layer;
            region.imageExtent={w,h,1};
            if(scaled)barrier(source,VK_IMAGE_LAYOUT_UNDEFINED,dst);
            else region.imageOffset=offset;
            vkCmdCopyBufferToImage(cmd,upload,scaled?source:out,dst,1,&region);
            if(scaled)barrier(source,dst,src);
        }
        if(scaled){
            VkImageBlit blit{};
            blit.srcSubresource=blit.dstSubresource=layer;
            blit.srcOffsets[1]={int32_t(w),int32_t(h),1};
            blit.dstOffsets[0]=offset;
            blit.dstOffsets[1]={offset.x+int32_t(rect.extent.width),offset.y+int32_t(rect.extent.height),1};
            vkCmdBlitImage(cmd,source,src,out,dst,1,&blit,filter);
        }else if(game){
            VkImageCopy copy{};
            copy.srcSubresource=copy.dstSubresource=layer;
            copy.dstOffset=offset;
            copy.extent={w,h,1};
            vkCmdCopyImage(cmd,game,src,out,dst,1,&copy);
        }
        barrier(out,dst,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        require(vkEndCommandBuffer(cmd),"VI2 end");
    }
    bool send(VkImage image,const uint32_t* pixels,uint32_t w,uint32_t h,VkRect2D rect,bool optional=false){
        if(!chain)throw std::runtime_error("VI2 presenter is closed");
        rect=validate(rect);
        // An extrapolated view must never queue behind the next live
        // frame. Leave the semaphore and pending fence owned by the
        // previous copy if it still occupies the transfer command buffer.
        const auto waitResult=vkWaitForFences(device,1,&fence,VK_TRUE,optional?0:timeout);
        if(optional && waitResult==VK_TIMEOUT)return false;
        transferTimedOut=waitResult==VK_TIMEOUT;
        require(waitResult,"VI2 previous transfer");
        transferPending=false;
        if(pixels)stage(pixels,w,h);
        for(int attempt=0;;++attempt){
            uint32_t index{};
            auto result=vkAcquireNextImageKHR(device,chain,optional?0:timeout,acquired,VK_NULL_HANDLE,&index);
            if(optional && (result==VK_NOT_READY || result==VK_TIMEOUT))return false;
            if(result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR){
                record(images.at(index),image,w,h,rect);
                VkPipelineStageFlags wait=transfer;
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                si.waitSemaphoreCount=si.signalSemaphoreCount=si.commandBufferCount=1;
                si.pWaitSemaphores=&acquired;
                si.pWaitDstStageMask=&wait;
                si.pCommandBuffers=&cmd;
                si.pSignalSemaphores=&ready[index];
                require(vkResetFences(device,1,&fence),"VI2 reset fence");
                require(vkQueueSubmit(queue,1,&si,fence),"VI2 submit");
                transferPending=true;
                VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
                info.waitSemaphoreCount=info.swapchainCount=1;
                info.pWaitSemaphores=&ready[index];
                info.pSwapchains=&chain;
                info.pImageIndices=&index;
                result=vkQueuePresentKHR(queue,&info);
                if(result==VK_SUCCESS || result==VK_SUBOPTIMAL_KHR)return true;
                if(result!=VK_ERROR_OUT_OF_DATE_KHR || attempt)require(result,"vkQueuePresentKHR");
            }else if(result!=VK_ERROR_OUT_OF_DATE_KHR || attempt)require(result,"vkAcquireNextImageKHR");
            if(stalled())throw std::runtime_error("VI2 resize transfer timeout");
            require(vkDeviceWaitIdle(device),"VI2 resize");
            destroyChain();
            createChain();
        }
        return false;
    }
public:
    ViPresent()=default;
    ViPresent(const ViPresent&)=delete;
    ViPresent& operator=(const ViPresent&)=delete;
    ~ViPresent(){close();}

    void open(VkInstance inst,VkPhysicalDevice gpu,VkDevice dev,uint32_t family,VkQueue q){
        if(device)throw std::runtime_error("VI2 presenter already open");
        instance=inst;
        physical=gpu;
        device=dev;
        queue=q;
        auto* window=nwindowGetDefault();
        auto result=nwindowSetDimensions(window,width,height);
        if(R_FAILED(result))throw std::runtime_error("VI2 dimensions failed "+std::to_string(result));
        VkViSurfaceCreateInfoNN ci{VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN};
        ci.window=window;
        require(vkCreateViSurfaceNN(instance,&ci,nullptr,&surface),"vkCreateViSurfaceNN");
        VkBool32 supported{};
        require(vkGetPhysicalDeviceSurfaceSupportKHR(physical,family,surface,&supported),"VI2 support");
        if(!supported)throw std::runtime_error("Queue cannot present to VI2");
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical,format,&properties);
        auto flags=properties.optimalTilingFeatures;
        if(!(flags&VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(flags&VK_FORMAT_FEATURE_BLIT_DST_BIT))
            throw std::runtime_error("VI2 RGBA8 blits unsupported");
        filter=(flags&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)?VK_FILTER_LINEAR:VK_FILTER_NEAREST;
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex=family;
        pi.flags=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        require(vkCreateCommandPool(device,&pi,nullptr,&pool),"VI2 command pool");
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=pool;
        ai.commandBufferCount=1;
        ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        require(vkAllocateCommandBuffers(device,&ai,&cmd),"VI2 command buffer");
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags=VK_FENCE_CREATE_SIGNALED_BIT;
        require(vkCreateFence(device,&fi,nullptr,&fence),"VI2 fence");
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        require(vkCreateSemaphore(device,&si,nullptr,&acquired),"VI2 acquire semaphore");
        createChain();
    }
    // The caller submits the 1280x720 RGBA8 target on the same queue, with
    // a barrier into TRANSFER_SRC_OPTIMAL. No device-to-host copy is needed.
    void present(VkImage image,VkRect2D target={}){
        if(!image)throw std::runtime_error("Missing game image");
        send(image,nullptr,width,height,target);
    }
    bool tryRedraw(VkImage image,VkRect2D target){
        return send(image,nullptr,width,height,target,true);
    }
    void presentCpu(const uint32_t* rgba,uint32_t w,uint32_t h,VkRect2D target={}){
        if(!rgba || !((w==width && h==height) || (w==width/2 && h==height/2)))
            throw std::runtime_error("Invalid VI2 CPU frame");
        send({},rgba,w,h,target);
    }
    // Used only when the renderer quarantines the entire device after a
    // GPU hang. Waiting for device idle on that path may never return.
    bool stalled() noexcept {
        if(transferTimedOut)return true;
        if(!device || !transferPending)return false;
        transferTimedOut=vkWaitForFences(device,1,&fence,VK_TRUE,timeout)==VK_TIMEOUT;
        transferPending=transferTimedOut;
        return transferTimedOut;
    }
    void abandon() noexcept { device={}; }
    void close() noexcept {
        if(!device)return;
        vkDeviceWaitIdle(device);
        if(pool)vkDestroyCommandPool(device,pool,nullptr);
        destroyChain();
        if(fence)vkDestroyFence(device,fence,nullptr);
        if(acquired)vkDestroySemaphore(device,acquired,nullptr);
        for(auto* s:{&half,&full}){
            if(s->image)vkDestroyImage(device,s->image,nullptr);
            if(s->memory)vkFreeMemory(device,s->memory,nullptr);
            *s={};
        }
        if(mapped)vkUnmapMemory(device,uploadMemory);
        if(upload)vkDestroyBuffer(device,upload,nullptr);
        if(uploadMemory)vkFreeMemory(device,uploadMemory,nullptr);
        if(surface)vkDestroySurfaceKHR(instance,surface,nullptr);
        mapped=nullptr;
        upload={};uploadMemory={};pool={};cmd={};fence={};acquired={};
        surface={};instance={};physical={};device={};queue={};
    }
};

} // namespace band3::gpu
