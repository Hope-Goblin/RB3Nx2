// SPDX-License-Identifier: GPL-2.0-only
// The venue and highway share a native 720p image. Present that image
// directly on VI, except when CPU composition or readback is required.
#include "vulkan.h"
#include "scene_data.h"
#include "mesh_cache.h"
#include "track_motion.h"
#include "shaders.h"
#ifdef __SWITCH2__
#define VK_USE_PLATFORM_VI_NN
#include <switch.h>
#endif
#include <vulkan/vulkan.h>
#ifdef __SWITCH2__
#include "vi_present.h"
#endif
#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace band3::gpu {
namespace {
constexpr uint32_t W=1280,H=720,pixels=W*H;
constexpr size_t MiB=1024*1024, matrixBytes=2*MiB;
constexpr uint32_t maxSets=1536;
constexpr VkFormat rgba=VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkImageAspectFlags color=VK_IMAGE_ASPECT_COLOR_BIT;
constexpr VkImageSubresourceRange range{color,0,1,0,1};
constexpr VkImageSubresourceLayers layer{color,0,0,1};
constexpr VkExtent3D size3{W,H,1};
constexpr VkRect2D full{{0,0},{W,H}};
constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr auto undef=VK_IMAGE_LAYOUT_UNDEFINED;
constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto attachment=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkShaderStageFlags both=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
using Clock=std::chrono::steady_clock;
void check(VkResult r,const char* op){
    if(r!=VK_SUCCESS)throw std::runtime_error(std::string(op)+" returned "+std::to_string(int(r)));
}
#define VK_TRY(fn,...) check(fn(__VA_ARGS__),#fn)
struct Image {
    VkImage image{};
    VkDeviceMemory mem{};
    VkImageView view{};
    VkDeviceSize bytes{};
};
struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory mem{};
    uint8_t* mapped{};
    size_t size{};
    bool coherent{};
};
struct Texture {
    Image image{};
    std::weak_ptr<const render::Texture> owner;
    VkDescriptorSet set{};
    uint64_t used{};
};
struct Batch {
    SceneData data;
    VkDeviceSize vertex{},index{};
    std::vector<VkDescriptorSet> sets;
    void release(){ data.draws.clear(); sets.clear(); }
};
struct Scope { VkPipelineStageFlags stage; VkAccessFlags access; };
Scope scope(VkImageLayout layout) {
    switch(layout) {
    case src:return {VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT};
    case dst:return {VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT};
    case sampled:return {VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT};
    case attachment:return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT};
    default:return {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,0};
    }
}
uint64_t micros(Clock::time_point t){
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-t).count();
}
}
struct Renderer::Impl {
    void (*log)(const char*){};
    void (*checkpoint)(){};
    VkInstance inst{};
#ifdef __SWITCH2__
    ViPresent display;
    VkDebugUtilsMessengerEXT messenger{};
    PFN_vkDestroyDebugUtilsMessengerEXT destroyDebug{};
    std::atomic<unsigned> errors{};
    static VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT,
        VkDebugUtilsMessageTypeFlagsEXT,const VkDebugUtilsMessengerCallbackDataEXT* data,void* user){
        auto& self=*static_cast<Impl*>(user);
        if(data && data->pMessage && !self.redrawing.load() && self.errors.fetch_add(1)<8){
            try{self.info("Vulkan driver "+std::string(data->pMessage).substr(0,512));}catch(...){}
        }
        return VK_FALSE;
    }
#endif
    VkPhysicalDevice physical{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice dev{};
    VkQueue queue{};
    uint32_t family{};
    VkCommandPool commands{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkFormat zFormat{};
    VkRenderPass pass{},contactPass{};
    VkFramebuffer fb{},contactFb{};
    VkPipeline contactPipe{};
    VkDescriptorSet contactSet{};
    bool canSampleDepth{};
    uint64_t contactFrames{};
    VkDescriptorPool pool{};
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipelineLayout{};
    VkPipelineCache pipelines{};
    VkShaderModule vs{},fs{},contactVs{},contactFs{};
    VkPipeline variants[8][5]{};
    VkSampler sampler{},linearSampler{};
    Image target{},depth{},history{};
    Buffer arena{},palette{},readback{};
    Buffer meshStore{};
    MeshCache meshes;
    bool triedMeshStore{};
    size_t cursor{};
    std::vector<Buffer> overflow;
    std::unordered_map<const render::Texture*,Texture> textures;
    Batch venue,hud;
    std::vector<uint32_t> expanded;
    VkClearColorValue clear{};
    bool resident{},pending{},inFlight{},trackReady{},drawn{};
    std::atomic<bool> redrawing{};
#ifdef __SWITCH2__
    VkRect2D lastRect=full;
#endif
    uint64_t directFrames{},menus{},litPasses{},filteredPasses{};
    uint64_t serial{},worlds{},drawCalls{},uploadCount{},timeUs{},waitUs{},packUs{},texBytes{};
    void info(const std::string& s){ if(log)log(s.c_str()); }
    void tick(){ if(checkpoint && !redrawing.load())checkpoint(); }
    void open(){
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName="RB3Nx2";app.apiVersion=VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};ci.pApplicationInfo=&app;
#ifdef __SWITCH2__
        const char* names[]={"VK_KHR_surface","VK_NN_vi_surface","VK_EXT_debug_utils"};
        ci.enabledExtensionCount=2;ci.ppEnabledExtensionNames=names;
        uint32_t countExt=0;
        if(vkEnumerateInstanceExtensionProperties(nullptr,&countExt,nullptr)==VK_SUCCESS){
            std::vector<VkExtensionProperties> props(countExt);
            if(vkEnumerateInstanceExtensionProperties(nullptr,&countExt,props.data())==VK_SUCCESS)
                for(const auto& prop:props)if(!std::strcmp(prop.extensionName,names[2]))ci.enabledExtensionCount=3;
        }
#endif
        VK_TRY(vkCreateInstance,&ci,nullptr,&inst);
#ifdef __SWITCH2__
        if(ci.enabledExtensionCount==3){
            auto create=reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(inst,"vkCreateDebugUtilsMessengerEXT"));
            destroyDebug=reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(inst,"vkDestroyDebugUtilsMessengerEXT"));
            VkDebugUtilsMessengerCreateInfoEXT dm{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            dm.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            dm.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            dm.pfnUserCallback=message;dm.pUserData=this;
            if(create && destroyDebug && create(inst,&dm,nullptr,&messenger)!=VK_SUCCESS)messenger={};
        }
        info("Vulkan enumerating devices before framebuffer and guest allocation");
#endif
        uint32_t n=0;
        VK_TRY(vkEnumeratePhysicalDevices,inst,&n,nullptr);
        if(!n)throw std::runtime_error("no Vulkan devices");
        std::vector<VkPhysicalDevice> devices(n);
        VK_TRY(vkEnumeratePhysicalDevices,inst,&n,devices.data());
        VkPhysicalDeviceProperties chosen{};
        for(auto gpu:devices){
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(gpu,&props);
            if(physical && props.deviceType!=VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)continue;
            if(props.limits.maxStorageBufferRange<matrixBytes || matrixBytes%props.limits.minStorageBufferOffsetAlignment)continue;
            uint32_t count=0;
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,nullptr);
            std::vector<VkQueueFamilyProperties> qs(count);
            vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,qs.data());
            for(uint32_t q=0;q<count;++q)if(qs[q].queueCount && (qs[q].queueFlags&VK_QUEUE_GRAPHICS_BIT)){
                physical=gpu;family=q;chosen=props;break;
            }
        }
        if(!physical)throw std::runtime_error("no graphics queue");
        info(std::string("Vulkan device ")+chosen.deviceName+" driver "+std::to_string(chosen.driverVersion));
        for(auto f:{VK_FORMAT_D32_SFLOAT,VK_FORMAT_D16_UNORM}){
            VkFormatProperties props{};vkGetPhysicalDeviceFormatProperties(physical,f,&props);
            if(props.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT){
                zFormat=f;
                // D16 cannot reliably resolve small depth differences in
                // the game's reverse-Z range. Keep it as a render-only fallback.
                canSampleDepth=f==VK_FORMAT_D32_SFLOAT &&
                    (props.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
                break;
            }
        }
        if(!zFormat)throw std::runtime_error("no depth format");
        vkGetPhysicalDeviceMemoryProperties(physical,&memory);
        float priority=1.f;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueFamilyIndex=family;qi.queueCount=1;qi.pQueuePriorities=&priority;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        di.queueCreateInfoCount=1;di.pQueueCreateInfos=&qi;
#ifdef __SWITCH2__
        const char* swapchain="VK_KHR_swapchain";
        di.enabledExtensionCount=1;di.ppEnabledExtensionNames=&swapchain;
#endif
        VK_TRY(vkCreateDevice,physical,&di,nullptr,&dev);
        vkGetDeviceQueue(dev,family,0,&queue);
        VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        cp.queueFamilyIndex=family;cp.flags=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        VK_TRY(vkCreateCommandPool,dev,&cp,nullptr,&commands);
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool=commands;ca.commandBufferCount=1;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        VK_TRY(vkAllocateCommandBuffers,dev,&ca,&cmd);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK_TRY(vkCreateFence,dev,&fi,nullptr,&fence);
        createBuffer(arena,16*MiB,VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        createBuffer(palette,2*matrixBytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        createBuffer(readback,4*pixels,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true);
        createTargets();
        createBindings();
        if(canSampleDepth){
            try{createContact();}
            catch(const std::exception& e){
                canSampleDepth=false;
                info(std::string("Contact shading unavailable. ")+e.what());
            }
        }
    }
    void allocate(VkMemoryRequirements req,VkDeviceMemory& mem,bool host,bool cached,bool* coherent=nullptr){
        int best=-1;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize=req.size;
        for(uint32_t i=0;i<memory.memoryTypeCount;++i)if(req.memoryTypeBits&(1u<<i)){
            auto flags=memory.memoryTypes[i].propertyFlags;
            if(host && !(flags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))continue;
            if(flags&VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)continue;
            bool sync=flags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            // Keep streamed geometry local to the GPU when the same memory
            // is host visible. Readback instead benefits from CPU caching.
            const bool local=flags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            const bool readable=flags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
            int rank=host?(int(sync)+2*int(cached?readable:local)):int(local);
            if(rank>best){
                best=rank;ai.memoryTypeIndex=i;
                if(coherent)*coherent=sync;
            }
        }
        if(best<0)throw std::runtime_error("missing compatible memory type");
        VK_TRY(vkAllocateMemory,dev,&ai,nullptr,&mem);
    }
    void createBuffer(Buffer& b,size_t bytes,VkBufferUsageFlags flags,bool cached=false){
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=bytes;bi.usage=flags;
        VK_TRY(vkCreateBuffer,dev,&bi,nullptr,&b.buffer);
        VkMemoryRequirements req{};vkGetBufferMemoryRequirements(dev,b.buffer,&req);
        allocate(req,b.mem,true,cached,&b.coherent);
        VK_TRY(vkBindBufferMemory,dev,b.buffer,b.mem,0);
        void* ptr=nullptr;VK_TRY(vkMapMemory,dev,b.mem,0,VK_WHOLE_SIZE,0,&ptr);
        b.mapped=static_cast<uint8_t*>(ptr);b.size=bytes;
    }
    void syncMemory(Buffer& b,bool toDevice){
        if(b.coherent)return;
        VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};r.memory=b.mem;r.size=VK_WHOLE_SIZE;
        if(toDevice)VK_TRY(vkFlushMappedMemoryRanges,dev,1,&r);
        else VK_TRY(vkInvalidateMappedMemoryRanges,dev,1,&r);
    }
    void createImage(Image& im,uint32_t w,uint32_t h,VkFormat format,VkImageUsageFlags usage,VkImageAspectFlags aspect){
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType=VK_IMAGE_TYPE_2D;ii.format=format;ii.extent={w,h,1};
        ii.mipLevels=1;ii.arrayLayers=1;ii.samples=VK_SAMPLE_COUNT_1_BIT;ii.usage=usage;
        ii.tiling=VK_IMAGE_TILING_OPTIMAL;
        VK_TRY(vkCreateImage,dev,&ii,nullptr,&im.image);
        VkMemoryRequirements req{};vkGetImageMemoryRequirements(dev,im.image,&req);
        allocate(req,im.mem,false,false);im.bytes=req.size;
        VK_TRY(vkBindImageMemory,dev,im.image,im.mem,0);
        if(aspect){
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image=im.image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;vi.subresourceRange={aspect,0,1,0,1};
            VK_TRY(vkCreateImageView,dev,&vi,nullptr,&im.view);
        }
    }
    void createTargets(){
        constexpr VkImageUsageFlags copy=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        createImage(target,W,H,rgba,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|copy,color);
        createImage(history,W,H,rgba,copy,0);
        if(canSampleDepth){
            try{
                createImage(depth,W,H,zFormat,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|
                    VK_IMAGE_USAGE_SAMPLED_BIT,VK_IMAGE_ASPECT_DEPTH_BIT);
            }catch(const std::exception&){destroy(depth);canSampleDepth=false;}
        }
        if(!canSampleDepth)
            createImage(depth,W,H,zFormat,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,VK_IMAGE_ASPECT_DEPTH_BIT);
        VkAttachmentDescription a[2]{};
        a[0].format=rgba;a[0].samples=VK_SAMPLE_COUNT_1_BIT;
        a[0].loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a[0].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        a[0].initialLayout=a[0].finalLayout=attachment;
        a[1].format=zFormat;a[1].samples=VK_SAMPLE_COUNT_1_BIT;
        a[1].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a[1].storeOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a[1].initialLayout=undef;a[1].finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        for(auto& e:a){e.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;e.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;}
        if(canSampleDepth)a[1].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        VkAttachmentReference c{0,attachment},z{1,a[1].finalLayout};
        VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&c;sub.pDepthStencilAttachment=&z;
        VkSubpassDependency dep{};
        dep.srcSubpass=VK_SUBPASS_EXTERNAL;dep.dstSubpass=0;
        dep.srcStageMask=dep.dstStageMask=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.srcAccessMask=VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dep.dstAccessMask=dep.srcAccessMask|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
        VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        ri.attachmentCount=2;ri.pAttachments=a;ri.subpassCount=1;ri.pSubpasses=&sub;
        ri.dependencyCount=1;ri.pDependencies=&dep;
        VK_TRY(vkCreateRenderPass,dev,&ri,nullptr,&pass);
        VkImageView views[]{target.view,depth.view};
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass=pass;fi.attachmentCount=2;fi.pAttachments=views;fi.width=W;fi.height=H;fi.layers=1;
        VK_TRY(vkCreateFramebuffer,dev,&fi,nullptr,&fb);
    }
    template<size_t N> void shader(VkShaderModule& module,const uint32_t (&words)[N]){
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize=sizeof(words);ci.pCode=words;
        VK_TRY(vkCreateShaderModule,dev,&ci,nullptr,&module);
    }
    void createBindings(){
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.minFilter=si.magFilter=VK_FILTER_NEAREST;
        si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;
        VK_TRY(vkCreateSampler,dev,&si,nullptr,&sampler);
        si.minFilter=si.magFilter=VK_FILTER_LINEAR;
        VK_TRY(vkCreateSampler,dev,&si,nullptr,&linearSampler);
        constexpr auto imageType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        constexpr auto matrixType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
        VkDescriptorSetLayoutBinding b[]={{0,imageType,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr},
                                         {1,matrixType,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr},
                                         {2,imageType,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount=3;li.pBindings=b;
        VK_TRY(vkCreateDescriptorSetLayout,dev,&li,nullptr,&layout);
        VkDescriptorPoolSize sizes[]={{imageType,2*(maxSets+1)},{matrixType,maxSets+1}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets=maxSets+1;pi.poolSizeCount=2;pi.pPoolSizes=sizes;
        pi.flags=VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        VK_TRY(vkCreateDescriptorPool,dev,&pi,nullptr,&pool);
        VkPushConstantRange push{both,0,sizeof(Push)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.pSetLayouts=&layout;pli.setLayoutCount=1;pli.pPushConstantRanges=&push;pli.pushConstantRangeCount=1;
        VK_TRY(vkCreatePipelineLayout,dev,&pli,nullptr,&pipelineLayout);
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        VK_TRY(vkCreatePipelineCache,dev,&ci,nullptr,&pipelines);
        shader(vs,kVertexSpv);shader(fs,kFragmentSpv);
    }
    VkPipeline pipeline(uint32_t blend,uint32_t z,bool contact=false){
        if(blend>=8)blend=1;
        if(z>=5)z=1;
        auto& result=contact?contactPipe:variants[blend][z];
        if(result)return result;
        VkPipelineShaderStageCreateInfo stages[2]{};
        for(auto& s:stages){s.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;s.pName="main";}
        stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=contact?contactVs:vs;
        stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=contact?contactFs:fs;
        using V=PackedVertex;
        VkVertexInputBindingDescription binding{0,sizeof(V),VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[]={
            {0,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(V,pos)},
            {1,0,VK_FORMAT_R32G32_SFLOAT,offsetof(V,uv)},
            {2,0,VK_FORMAT_R8G8B8A8_UNORM,offsetof(V,color)},
            {3,0,VK_FORMAT_R8G8B8A8_UINT,offsetof(V,bone)},
            {4,0,VK_FORMAT_R32G32B32A32_SFLOAT,offsetof(V,weight)},
            {5,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(V,nrm)}};
        VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vertex.vertexBindingDescriptionCount=1;vertex.pVertexBindingDescriptions=&binding;
        vertex.vertexAttributeDescriptionCount=6;vertex.pVertexAttributeDescriptions=attrs;
        if(contact)vertex.vertexAttributeDescriptionCount=vertex.vertexBindingDescriptionCount=0;
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount=1;viewport.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.frontFace=VK_FRONT_FACE_CLOCKWISE;raster.polygonMode=VK_POLYGON_MODE_FILL;raster.lineWidth=1.f;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable=z!=0;ds.depthWriteEnable=z==1 || z==3 || z==4;
        ds.depthCompareOp=z==3?VK_COMPARE_OP_ALWAYS:z==1?VK_COMPARE_OP_GREATER:VK_COMPARE_OP_GREATER_OR_EQUAL;
        VkPipelineColorBlendAttachmentState a{};
        if(blend)a.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT;
        a.blendEnable=blend>1;
        a.srcColorBlendFactor=blend==3 || blend==4?VK_BLEND_FACTOR_SRC_ALPHA:
            blend==6?VK_BLEND_FACTOR_DST_COLOR:VK_BLEND_FACTOR_ONE;
        a.dstColorBlendFactor=blend==3 || blend==7?VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
            blend==6?VK_BLEND_FACTOR_ZERO:VK_BLEND_FACTOR_ONE;
        a.colorBlendOp=blend==5?VK_BLEND_OP_REVERSE_SUBTRACT:VK_BLEND_OP_ADD;
        a.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        bs.attachmentCount=1;bs.pAttachments=&a;
        VkDynamicState dynamic[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount=2;dyn.pDynamicStates=dynamic;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount=2;ci.pStages=stages;ci.pVertexInputState=&vertex;
        ci.pInputAssemblyState=&assembly;ci.pViewportState=&viewport;ci.pRasterizationState=&raster;
        ci.pMultisampleState=&samples;ci.pDepthStencilState=&ds;ci.pColorBlendState=&bs;
        ci.pDynamicState=&dyn;ci.layout=pipelineLayout;ci.renderPass=contact?contactPass:pass;
        VK_TRY(vkCreateGraphicsPipelines,dev,pipelines,1,&ci,nullptr,&result);
        return result;
    }
    void createContact(){
        VkAttachmentDescription a{};
        a.format=rgba;a.samples=VK_SAMPLE_COUNT_1_BIT;
        a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout=a.finalLayout=attachment;
        VkAttachmentReference c{0,attachment};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount=1;sub.pColorAttachments=&c;
        VkRenderPassCreateInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        ri.attachmentCount=1;ri.pAttachments=&a;ri.subpassCount=1;ri.pSubpasses=&sub;
        VK_TRY(vkCreateRenderPass,dev,&ri,nullptr,&contactPass);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass=contactPass;fi.attachmentCount=1;fi.pAttachments=&target.view;
        fi.width=W;fi.height=H;fi.layers=1;
        VK_TRY(vkCreateFramebuffer,dev,&fi,nullptr,&contactFb);
        shader(contactVs,kContactVertexSpv);shader(contactFs,kContactFragmentSpv);
        pipeline(6,0,true);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;
        VK_TRY(vkAllocateDescriptorSets,dev,&ai,&contactSet);
        VkDescriptorImageInfo ii{sampler,depth.view,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo bi{palette.buffer,0,matrixBytes};
        VkWriteDescriptorSet writes[3]{};
        for(uint32_t i=0;i<3;++i){
            auto& w=writes[i];
            w.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w.dstSet=contactSet;
            w.dstBinding=i;w.descriptorCount=1;
            if(i==1){w.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;w.pBufferInfo=&bi;}
            else {w.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w.pImageInfo=&ii;}
        }
        vkUpdateDescriptorSets(dev,3,writes,0,nullptr);
        info("Vulkan depth contact shading ready");
    }
    void depthBarrier(bool toRead){
        constexpr auto z=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        constexpr auto read=VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        constexpr auto zStage=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto pixel=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.image=depth.image;b.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1};
        b.oldLayout=toRead?z:read;b.newLayout=toRead?read:z;
        b.srcAccessMask=toRead?VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT:VK_ACCESS_SHADER_READ_BIT;
        b.dstAccessMask=toRead?VK_ACCESS_SHADER_READ_BIT:VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        vkCmdPipelineBarrier(cmd,toRead?zStage:pixel,toRead?pixel:zStage,0,0,nullptr,0,nullptr,1,&b);
    }
    void contactShadows(){
        if(!canSampleDepth || !venue.data.lit)return;
        barrier(target,attachment,attachment);
        depthBarrier(true);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass=contactPass;begin.framebuffer=contactFb;begin.renderArea=full;
        vkCmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,contactPipe);
        const VkViewport v{0,0,float(W),float(H),0,1};
        vkCmdSetViewport(cmd,0,1,&v);vkCmdSetScissor(cmd,0,1,&full);
        constexpr uint32_t zero=0;
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelineLayout,0,1,&contactSet,1,&zero);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndRenderPass(cmd);
        depthBarrier(false);
        ++contactFrames;
    }
    void barrier(const Image& im,VkImageLayout from,VkImageLayout to){
        auto in=scope(from),out=scope(to);
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask=in.access;b.dstAccessMask=out.access;b.oldLayout=from;b.newLayout=to;
        b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.image=im.image;b.subresourceRange=range;
        vkCmdPipelineBarrier(cmd,in.stage,out.stage,0,0,nullptr,0,nullptr,1,&b);
    }
    void copy(const Image& a,const Image& b){
        VkImageCopy c{layer,{0,0,0},layer,{0,0,0},size3};
        vkCmdCopyImage(cmd,a.image,src,b.image,dst,1,&c);
    }
    size_t append(const void* data,size_t bytes){
        size_t offset=(cursor+15)&~size_t(15);
        if(offset+bytes>arena.size)throw std::runtime_error("geometry buffer overflow");
        if(bytes)std::memcpy(arena.mapped+offset,data,bytes);
        cursor=offset+bytes;
        return offset;
    }
    void transfer(const Image& im,uint32_t w,uint32_t h,const uint32_t* data){
        const size_t bytes=size_t(w)*h*4;
        VkBufferImageCopy c{};c.imageSubresource=layer;c.imageExtent={w,h,1};
        VkBuffer buffer=arena.buffer;
        if(cursor+15+bytes<=arena.size)c.bufferOffset=append(data,bytes);
        else {
            // One-off texture bursts during a venue change need not enlarge
            // the persistently mapped geometry buffer for the rest of a song.
            auto& extra=overflow.emplace_back();
            createBuffer(extra,bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            std::memcpy(extra.mapped,data,bytes);syncMemory(extra,true);
            buffer=extra.buffer;
        }
        vkCmdCopyBufferToImage(cmd,buffer,im.image,dst,1,&c);
    }
    void drop(Texture& t){
        texBytes-=t.image.bytes;
        if(t.set)VK_TRY(vkFreeDescriptorSets,dev,pool,1,&t.set);
        destroy(t.image);
    }
    void prune(bool pressure){
        for(auto it=textures.begin();it!=textures.end();){
            auto& t=it->second;
            if(it->first && t.used!=serial && (t.owner.expired() || (pressure && serial>t.used+1))){
                drop(t);it=textures.erase(it);
            }else ++it;
        }
    }
    VkDescriptorSet texture(const std::shared_ptr<const render::Texture>& ref){
        const auto* key=ref.get();
        if(key && (!key->width || !key->height || key->width>8192 || key->height>8192 ||
            key->rgba.size()<size_t(key->width)*key->height))key=nullptr;
        auto hit=textures.find(key);
        if(hit!=textures.end()){
            auto& t=hit->second;
            if(!key || !t.owner.expired()){ t.used=serial;return t.set; }
            drop(t);textures.erase(hit);
        }
        if(textures.size()>=maxSets || texBytes>200*MiB)prune(true);
        if(textures.size()>=maxSets || texBytes>320*MiB)throw std::runtime_error("texture cache full");
        auto& t=textures[key];t.used=serial;
        if(key)t.owner=ref;
        const uint32_t white=0xffffffffu,w=key?key->width:1,h=key?key->height:1;
        createImage(t.image,w,h,rgba,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,color);
        texBytes+=t.image.bytes;
        barrier(t.image,undef,dst);
        transfer(t.image,w,h,key?key->rgba.data():&white);
        barrier(t.image,dst,sampled);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool=pool;ai.descriptorSetCount=1;ai.pSetLayouts=&layout;
        VK_TRY(vkAllocateDescriptorSets,dev,&ai,&t.set);
        VkDescriptorImageInfo ii{sampler,t.image.view,sampled};
        VkDescriptorImageInfo linear{linearSampler,t.image.view,sampled};
        VkDescriptorBufferInfo bi{palette.buffer,0,matrixBytes};
        VkWriteDescriptorSet writes[3]{};
        for(auto& wri:writes){
            wri.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;wri.dstSet=t.set;wri.descriptorCount=1;
        }
        writes[0].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;writes[0].pImageInfo=&ii;
        writes[1].dstBinding=1;writes[1].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;writes[1].pBufferInfo=&bi;
        writes[2].dstBinding=2;writes[2].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;writes[2].pImageInfo=&linear;
        vkUpdateDescriptorSets(dev,3,writes,0,nullptr);
        if((++uploadCount%32)==0)tick();
        return t.set;
    }
    MeshCache* beginVenue(){
        if(!triedMeshStore){
            triedMeshStore=true;
            try{
                createBuffer(meshStore,16*MiB,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
            }catch(const std::exception&){
                destroy(meshStore);
                info("Vulkan mesh cache unavailable. Streaming all geometry");
            }
        }
        if(!meshStore.mapped)return nullptr;
        meshes.begin(meshStore.mapped,meshStore.size);
        return &meshes;
    }
    void geometry(Batch& b,size_t paletteOffset){
        auto& d=b.data;
        b.vertex=append(d.vertices.data(),sizeof(PackedVertex)*d.vertices.size());
        b.index=append(d.indices.data(),sizeof(uint16_t)*d.indices.size());
        size_t bytes=sizeof(render::Mat4)*d.matrices.size();
        if(bytes>matrixBytes)throw std::runtime_error("transform palette too large");
        if(bytes)std::memcpy(palette.mapped+paletteOffset,d.matrices.data(),bytes);
    }
    void prepare(Batch& b){
        litPasses+=b.data.lit;filteredPasses+=b.data.filtered;
        b.sets.clear();
        for(const Draw& d:b.data.draws){
            b.sets.push_back(texture(d.texture));
            pipeline(d.blend,d.zMode);
        }
    }
    void renderBatch(const Batch& b,uint32_t offset,float seconds=0){
        if(b.data.draws.empty())return;
        VkClearValue clears[2]{};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass=pass;begin.framebuffer=fb;begin.renderArea=full;
        begin.clearValueCount=2;begin.pClearValues=clears;
        vkCmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
        VkBuffer geometryBuffer{};
        constexpr VkDeviceSize zero=0;
        VkPipeline bound{};VkDescriptorSet last{};
        VkViewport prev{};
        for(size_t i=0;i<b.data.draws.size();++i){
            const Draw& d=b.data.draws[i];
            const auto buffer=d.resident?meshStore.buffer:arena.buffer;
            if(buffer!=geometryBuffer){
                geometryBuffer=buffer;
                vkCmdBindVertexBuffers(cmd,0,1,&geometryBuffer,d.resident?&zero:&b.vertex);
                vkCmdBindIndexBuffer(cmd,geometryBuffer,d.resident?0:b.index,VK_INDEX_TYPE_UINT16);
            }
            if(d.clearDepth){
                VkClearAttachment z{};z.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;
                VkClearRect rect{full,0,1};vkCmdClearAttachments(cmd,1,&z,1,&rect);
            }
            auto* v=d.viewport;
            if(v[0]!=prev.x || v[1]!=prev.y || v[2]!=prev.width || v[3]!=prev.height){
                prev={v[0],v[1],v[2],v[3],0.f,1.f};
                vkCmdSetViewport(cmd,0,1,&prev);
                const int x=std::clamp(int(std::floor(v[0])),0,int(W));
                const int y=std::clamp(int(std::floor(v[1])),0,int(H));
                const int endX=std::clamp(int(std::ceil(v[0]+v[2])),x,int(W));
                const int endY=std::clamp(int(std::ceil(v[1]+v[3])),y,int(H));
                VkRect2D rect{{x,y},{uint32_t(endX-x),uint32_t(endY-y)}};
                vkCmdSetScissor(cmd,0,1,&rect);
            }
            auto next=pipeline(d.blend,d.zMode);
            if(next!=bound){vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,next);bound=next;}
            if(b.sets[i]!=last){
                last=b.sets[i];
                vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,pipelineLayout,0,1,&last,1,&offset);
            }
            if(d.scrollSpeed>0 && seconds!=0){
                // TU5 translates the scrolling view in world Y. Reapply
                // that translation before projection, including the W term.
                auto push=d.push;
                for(int j=0;j<4;++j)push.vp.m[3][j]-=d.scrollSpeed*seconds*push.vp.m[1][j];
                vkCmdPushConstants(cmd,pipelineLayout,both,0,sizeof(Push),&push);
            }else vkCmdPushConstants(cmd,pipelineLayout,both,0,sizeof(Push),&d.push);
            vkCmdDrawIndexed(cmd,d.indexCount,1,d.firstIndex,d.vertexOffset,0);
            ++drawCalls;
        }
        vkCmdEndRenderPass(cmd);
    }
    void submit(bool read,bool uploads){
        VK_TRY(vkEndCommandBuffer,cmd);
        if(uploads){syncMemory(arena,true);syncMemory(palette,true);}
        if(meshes.dirty){syncMemory(meshStore,true);meshes.dirty=false;}
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cmd;
#ifndef __SWITCH2__
        // CPU profiles on a machine without a GPU. Everything up to the
        // submission runs as usual. The picture is plain grey, so menus and
        // songs still keep it as their background and take the live path.
        static const bool skip=std::getenv("NX2_TEST_SKIP_GPU")!=nullptr;
        if(skip && serial>2){
            if(read)std::memset(readback.mapped,0x70,4*pixels);
            return;
        }
#endif
        VK_TRY(vkResetFences,dev,1,&fence);
        VK_TRY(vkQueueSubmit,queue,1,&si,fence);
        inFlight=true;
        // The VI copy follows on the same queue. Guest work can overlap
        // this frame until the next write to a mapped buffer. Readbacks
        // (self-test, special gamma and desktop captures) still wait here.
        if(read){
            retire();
            syncMemory(readback,false);
        }
    }
    void retire(){
        if(!inFlight)return;
        const auto start=Clock::now();
        for(;;){
            const auto result=vkWaitForFences(dev,1,&fence,VK_TRUE,2000000);
            if(result==VK_SUCCESS)break;
            if(result!=VK_TIMEOUT)check(result,"vkWaitForFences");
            if(micros(start)>3000000)throw std::runtime_error("graphics fence timeout");
            tick();
        }
        waitUs+=micros(start);
        inFlight=false;
        for(auto& b:overflow)destroy(b);
        overflow.clear();
    }
    void beginFrame(){
        retire();
        VK_TRY(vkResetCommandPool,dev,commands,0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VK_TRY(vkBeginCommandBuffer,cmd,&bi);
    }
    void draw(const uint32_t* fallback,bool readPixels=true,bool staticMenu=false,float seconds=0){
        beginFrame();
        ++serial;
        if((serial&31)==0)prune(false);
        cursor=0;
        auto need=[](const SceneData& d){return d.vertices.size()*sizeof(PackedVertex)+
                                                d.indices.size()*sizeof(uint16_t)+32;};
        size_t bytes=need(hud.data)+(pending?need(venue.data):0);
        if(bytes>arena.size){
            if(bytes>128*MiB)throw std::runtime_error("scene above geometry budget");
            destroy(arena);
            createBuffer(arena,bytes+MiB,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        if(pending)geometry(venue,0);
        geometry(hud,matrixBytes);
        if(pending)prepare(venue);
        prepare(hud);
        // The previous VI copy reads the target on this queue after the
        // render fence. Include that transfer before overwriting it.
        barrier(target,drawn?src:undef,dst);
        if(pending){
            vkCmdClearColorImage(cmd,target.image,dst,&clear,1,&range);
            barrier(target,dst,attachment);
            renderBatch(venue,0);
            contactShadows();
            barrier(target,attachment,src);
            barrier(history,undef,dst);
            copy(target,history);
            barrier(history,dst,src);
            barrier(target,src,attachment);
            // The same render pass is also used by animated menu backgrounds.
            // Keep the venue counter specific to gameplay for 0.18/19 logs.
            if(!staticMenu)++worlds;
        }else{
            if(staticMenu && !resident){
                // Upload a frozen background exactly once. Only the
                // interactive overlay is rebuilt on subsequent updates.
                barrier(history,undef,dst);
                transfer(history,W,H,fallback);
                barrier(history,dst,src);
                resident=true;
            }
            if(resident)copy(history,target);
            else transfer(target,W,H,fallback);
            barrier(target,dst,attachment);
        }
        finishOverlay(seconds,readPixels,true);
        drawn=true;
        resident=resident || pending;
        pending=false;
        trackReady=resident && !staticMenu && std::any_of(hud.data.draws.begin(),hud.data.draws.end(),
            [](const Draw& d){return d.scrollSpeed>0;});
        if(!trackReady)hud.release();
        venue.release();
    }
    void finishOverlay(float seconds,bool readPixels,bool uploads){
        renderBatch(hud,matrixBytes,seconds);
        barrier(target,attachment,src);
        if(readPixels){
            VkBufferImageCopy read{};read.imageSubresource=layer;read.imageExtent=size3;
            vkCmdCopyImageToBuffer(cmd,target.image,src,readback.buffer,1,&read);
            VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
            host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            host.buffer=readback.buffer;host.size=VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        }
        submit(readPixels,uploads);
    }
    void warm(){
        // Test real fragment output and coherent readback before enabling
        // acceleration. No user image is displayed or included in the test.
        auto& data=hud.data;
        data.vertices.resize(3);
        auto& v=data.vertices;
        v[0].pos[0]=-1;v[0].pos[1]=-1;
        v[1].pos[0]=3;v[1].pos[1]=-1;
        v[2].pos[0]=-1;v[2].pos[1]=3;
        data.indices={0,1,2};
        auto& matrix=data.matrices.emplace_back();
        auto& d=data.draws.emplace_back();
        for(int i=0;i<4;++i)matrix.m[i][i]=d.push.vp.m[i][i]=d.push.color[i]=1.f;
        d.push.depth[1]=1.f;d.push.params[2]=2;
        auto tex=std::make_shared<render::Texture>();
        tex->width=tex->height=1;tex->rgba={0xff35b72du};
        d.texture=tex;d.viewport[2]=float(W);d.viewport[3]=float(H);
        d.blend=1;d.indexCount=3;
        std::vector<uint32_t> black(pixels,0xff000000u);
        draw(black.data());
        uint32_t sample=0;
        std::memcpy(&sample,readback.mapped+(H/2*W+W/2)*4,4);
        if(sample!=tex->rgba[0])throw std::runtime_error("textured triangle readback mismatch");
        hud.data={};
        // Every state that a draw can ask for, so that none is compiled in play.
        for(uint32_t b=0;b<8;++b){
            for(uint32_t z=0;z<5;++z)pipeline(b,z);
            tick();
        }
        serial=drawCalls=waitUs=uploadCount=0;
    }
    void destroy(Image& im){
        if(im.view)vkDestroyImageView(dev,im.view,nullptr);
        if(im.image)vkDestroyImage(dev,im.image,nullptr);
        if(im.mem)vkFreeMemory(dev,im.mem,nullptr);
        im={};
    }
    void destroy(Buffer& b){
        if(b.mapped)vkUnmapMemory(dev,b.mem);
        if(b.buffer)vkDestroyBuffer(dev,b.buffer,nullptr);
        if(b.mem)vkFreeMemory(dev,b.mem,nullptr);
        b={};
    }
    ~Impl(){
#ifdef __SWITCH2__
        if(messenger)destroyDebug(inst,messenger,nullptr);
        if(display.stalled()){display.abandon();return;}
#endif
        // Never free memory the device may still be using after a timeout.
        // Quarantine that one dead context until process exit instead.
        if(inFlight && vkWaitForFences(dev,1,&fence,VK_TRUE,3000000000ULL)==VK_TIMEOUT){
#ifdef __SWITCH2__
            display.abandon();
#endif
            return;
        }
#ifdef __SWITCH2__
        display.close();
#endif
        if(dev){
            if(commands)vkDestroyCommandPool(dev,commands,nullptr);
            if(fence)vkDestroyFence(dev,fence,nullptr);
            if(fb)vkDestroyFramebuffer(dev,fb,nullptr);
            if(contactFb)vkDestroyFramebuffer(dev,contactFb,nullptr);
            if(contactPipe)vkDestroyPipeline(dev,contactPipe,nullptr);
            if(contactPass)vkDestroyRenderPass(dev,contactPass,nullptr);
            if(contactVs)vkDestroyShaderModule(dev,contactVs,nullptr);
            if(contactFs)vkDestroyShaderModule(dev,contactFs,nullptr);
            for(auto& row:variants)for(auto v:row)if(v)vkDestroyPipeline(dev,v,nullptr);
            if(pipelines)vkDestroyPipelineCache(dev,pipelines,nullptr);
            if(vs)vkDestroyShaderModule(dev,vs,nullptr);
            if(fs)vkDestroyShaderModule(dev,fs,nullptr);
            if(pipelineLayout)vkDestroyPipelineLayout(dev,pipelineLayout,nullptr);
            if(pool)vkDestroyDescriptorPool(dev,pool,nullptr);
            if(layout)vkDestroyDescriptorSetLayout(dev,layout,nullptr);
            if(sampler)vkDestroySampler(dev,sampler,nullptr);
            if(linearSampler)vkDestroySampler(dev,linearSampler,nullptr);
            if(pass)vkDestroyRenderPass(dev,pass,nullptr);
            for(auto& [key,t]:textures)destroy(t.image);
            destroy(history);destroy(target);destroy(depth);
            destroy(readback);destroy(arena);destroy(palette);destroy(meshStore);
            for(auto& b:overflow)destroy(b);
            vkDestroyDevice(dev,nullptr);
        }
        if(inst)vkDestroyInstance(inst,nullptr);
    }
};
Renderer::Renderer()=default;
Renderer::~Renderer()=default;
bool Renderer::active() const {return bool(p);}
void Renderer::checkpoint(void (*fn)()){if(p)p->checkpoint=fn;}
void Renderer::close(){p.reset();}
#ifdef __SWITCH2__
bool Renderer::present(const uint32_t* rgbaPixels,uint32_t w,uint32_t h,
                       uint32_t left,uint32_t top,uint32_t width,uint32_t height){
    if(!p)return false;
    try{
        const VkRect2D rect{{int32_t(left),int32_t(top)},{width,height}};
        if(rgbaPixels)p->display.presentCpu(rgbaPixels,w,h,rect);
        else {
            p->display.present(p->target.image,rect);
            p->lastRect=rect;
            if(++p->directFrames==1)p->info("Vulkan first 720p image sent directly to VI");
        }
        return true;
    }catch(const std::exception& e){fail(e.what());return false;}
}
#endif
void Renderer::fail(const char* message){
    if(p && p->log){p->log("Vulkan disabled. Falling back to software");p->log(message);}
    p.reset();
}
bool Renderer::start(void (*log)(const char*),void (*checkpoint)()){
    if(p)return true;
    try{
        auto t=Clock::now();
        p=std::make_unique<Impl>();p->log=log;p->checkpoint=checkpoint;
        p->info("Vulkan starting 1280x720 renderer");
        p->open();
        p->info("Vulkan checking textured draw and warming pipelines");
        p->warm();
#ifdef __SWITCH2__
        p->display.open(p->inst,p->physical,p->dev,p->family,p->queue);
        p->info("Vulkan VI display acquired, 1280x720 FIFO");
#endif
        p->info("Vulkan ready, GPU self-test passed, warmup "+std::to_string(micros(t)/1000)+" ms");
        return true;
    }catch(const std::exception& e){fail(e.what());return false;}
}
void Renderer::resetWorld(){
    if(!p)return;
    p->trackReady=p->pending=p->resident=false;p->venue.release();p->hud.release();
}
bool Renderer::world(const render::FrameCapture& f){
    if(!p)return false;
    p->trackReady=false;p->hud.release();
    try{
        const auto start=Clock::now();
        const size_t end=std::min<size_t>(f.post_boundary,f.draws.size());
        p->retire(); // PackScene may write mapped persistent geometry.
        if(!PackScene(f,0,end,W,H,p->venue.data,p->beginVenue()) || p->venue.data.draws.empty()){
            resetWorld();return false;
        }
        for(int i=0;i<3;++i)p->clear.float32[i]=f.has_clear_color?
            std::clamp(f.clear_color[i],0.f,1.f):32.f/255.f;
        p->clear.float32[3]=1.f;
        p->pending=true;
        p->packUs+=micros(start);
        return true;
    }catch(const std::exception& e){fail(e.what());return false;}
}
bool Renderer::overlay(const render::FrameCapture& f,const std::vector<uint32_t>& background,
                       std::vector<uint32_t>& output,bool direct,bool staticMenu,const TrackMotion* motion){
    if(p)p->trackReady=false;
    if(!p || (background.size()!=pixels && background.size()!=pixels/4) || f.post_boundary>f.draws.size())return false;
    try{
        const auto start=Clock::now();
        if(staticMenu || (motion && (!std::isfinite(motion->correctionSeconds) ||
           std::abs(motion->correctionSeconds)>0.060f)))motion=nullptr;
        if(!PackScene(f,f.post_boundary,f.draws.size(),W,H,p->hud.data,nullptr,motion)){
            resetWorld();return false;
        }
        auto* base=background.data();
        // One transitional software picture may precede the first 3D pass.
        if(!p->pending && !p->resident && background.size()==pixels/4){
            p->expanded.resize(pixels);
            for(uint32_t y=0;y<H;y+=2){
                auto* row=p->expanded.data()+y*W;
                for(uint32_t x=0;x<W;x+=2)row[x]=row[x+1]=base[(y/2)*(W/2)+x/2];
                std::memcpy(row+W,row,W*4);
            }
            base=p->expanded.data();
        }
        p->draw(base,!direct,staticMenu,motion?motion->correctionSeconds:0);
        if(staticMenu)++p->menus;
        if(!direct){
            output.resize(pixels);
            std::memcpy(output.data(),p->readback.mapped,pixels*4);
        }
        p->timeUs+=micros(start)+p->packUs;p->packUs=0;
        const auto completed=p->serial-(p->inFlight?1:0);
        if(completed && (completed==1 || completed%120==0)){
            p->info("Vulkan frames "+std::to_string(completed)+", direct presents "+std::to_string(p->directFrames)+
                ", venues "+std::to_string(p->worlds)+", menu overlays "+std::to_string(p->menus)+
                ", resident hits "+std::to_string(p->meshes.hits)+", avoided MiB "+std::to_string(p->meshes.savedBytes/MiB)+
                ", draws "+std::to_string(p->drawCalls)+", uploads "+std::to_string(p->uploadCount)+
                ", texture MiB "+std::to_string(p->texBytes/MiB)+", mean render "+
                std::to_string(p->timeUs/p->serial)+" us, fence "+std::to_string(p->waitUs/p->serial)+" us, lit draws "+
                std::to_string(p->litPasses)+", filtered draws "+std::to_string(p->filteredPasses)+
                ", contact passes "+std::to_string(p->contactFrames));
        }
        return true;
    }catch(const std::exception& e){fail(e.what());return false;}
}
bool Renderer::canRedrawTrack() const {return p && p->trackReady;}
bool Renderer::redrawTrack(float seconds,std::vector<uint32_t>* readback){
    if(!canRedrawTrack() || !std::isfinite(seconds) || std::abs(seconds)>0.060f)return false;
#ifdef __SWITCH2__
    // The next genuine update takes priority over an optional in-between
    // view. Do not block the worker on a busy scene or a full VI FIFO.
    if(!readback && p->inFlight && vkGetFenceStatus(p->dev,p->fence)==VK_NOT_READY)return false;
#endif
    // The native worker never enters the guest mixer or its file logger.
    struct Reset{std::atomic<bool>& flag; ~Reset(){flag=false;}} reset{p->redrawing};
    p->redrawing=true;
    p->beginFrame();
    p->barrier(p->target,src,dst);
    p->copy(p->history,p->target);
    p->barrier(p->target,dst,attachment);
    p->finishOverlay(seconds,readback!=nullptr,false);
    if(readback){
        readback->resize(pixels);
        std::memcpy(readback->data(),p->readback.mapped,pixels*4);
    }
#ifdef __SWITCH2__
    else return p->display.tryRedraw(p->target.image,p->lastRect);
#endif
    return true;
}
} // namespace band3::gpu
