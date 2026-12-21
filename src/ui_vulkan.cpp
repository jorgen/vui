/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

// The Vulkan renderer (G30, G31). The loader is opened at run time (G6) and every entry point is
// fetched through vkGetInstanceProcAddr / vkGetDeviceProcAddr, so nothing is linked and a machine
// without Vulkan falls back to the GL stopgap. Vulkan 1.0 with a classic render pass: the most
// widely available shape, and everything this pipeline needs.

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "shaders/ui_spirv.h"
#include "ui_prim_store.h"
#include "ui_renderer.h"
#include "vui/context.h"

namespace vui::ui::detail
{
namespace
{
// ---- the loader, opened once and never closed, as EGL is (G11).
PFN_vkGetInstanceProcAddr load_loader()
{
  static PFN_vkGetInstanceProcAddr get = []() -> PFN_vkGetInstanceProcAddr
  {
#if defined(_WIN32)
    HMODULE library = LoadLibraryW(L"vulkan-1.dll");
    if (!library)
      return nullptr;
    return reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void *>(GetProcAddress(library, "vkGetInstanceProcAddr")));
#else
#if defined(__APPLE__)
    const char *names[] = {"libvulkan.1.dylib", "libvulkan.dylib", "libMoltenVK.dylib"};
#else
    const char *names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
    for (const char *name : names)
    {
      if (void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL))
        return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
    }
    return nullptr;
#endif
  }();
  return get;
}

#define VIO_VK_INSTANCE_FUNCTIONS(X)                                                                                                                                                                                       \
  X(vkDestroyInstance)                                                                                                                                                                                                     \
  X(vkEnumeratePhysicalDevices)                                                                                                                                                                                            \
  X(vkGetPhysicalDeviceProperties)                                                                                                                                                                                         \
  X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                                                                                                                              \
  X(vkGetPhysicalDeviceMemoryProperties)                                                                                                                                                                                   \
  X(vkEnumerateDeviceExtensionProperties)                                                                                                                                                                                  \
  X(vkCreateDevice)                                                                                                                                                                                                        \
  X(vkGetDeviceProcAddr)

#define VIO_VK_SURFACE_FUNCTIONS(X)                                                                                                                                                                                        \
  X(vkDestroySurfaceKHR)                                                                                                                                                                                                   \
  X(vkGetPhysicalDeviceSurfaceSupportKHR)                                                                                                                                                                                  \
  X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                                                                                                                                                                             \
  X(vkGetPhysicalDeviceSurfaceFormatsKHR)                                                                                                                                                                                  \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR)

#define VIO_VK_DEVICE_FUNCTIONS(X)                                                                                                                                                                                         \
  X(vkDestroyDevice)                                                                                                                                                                                                       \
  X(vkGetDeviceQueue)                                                                                                                                                                                                      \
  X(vkDeviceWaitIdle)                                                                                                                                                                                                      \
  X(vkCreateImageView)                                                                                                                                                                                                     \
  X(vkDestroyImageView)                                                                                                                                                                                                    \
  X(vkCreateRenderPass)                                                                                                                                                                                                    \
  X(vkDestroyRenderPass)                                                                                                                                                                                                   \
  X(vkCreateFramebuffer)                                                                                                                                                                                                   \
  X(vkDestroyFramebuffer)                                                                                                                                                                                                  \
  X(vkCreateShaderModule)                                                                                                                                                                                                  \
  X(vkDestroyShaderModule)                                                                                                                                                                                                 \
  X(vkCreatePipelineLayout)                                                                                                                                                                                                \
  X(vkDestroyPipelineLayout)                                                                                                                                                                                               \
  X(vkCreateGraphicsPipelines)                                                                                                                                                                                             \
  X(vkDestroyPipeline)                                                                                                                                                                                                     \
  X(vkCreateCommandPool)                                                                                                                                                                                                   \
  X(vkDestroyCommandPool)                                                                                                                                                                                                  \
  X(vkAllocateCommandBuffers)                                                                                                                                                                                              \
  X(vkBeginCommandBuffer)                                                                                                                                                                                                  \
  X(vkEndCommandBuffer)                                                                                                                                                                                                    \
  X(vkCmdBeginRenderPass)                                                                                                                                                                                                  \
  X(vkCmdEndRenderPass)                                                                                                                                                                                                    \
  X(vkCmdBindPipeline)                                                                                                                                                                                                     \
  X(vkCmdBindVertexBuffers)                                                                                                                                                                                                \
  X(vkCmdSetViewport)                                                                                                                                                                                                      \
  X(vkCmdSetScissor)                                                                                                                                                                                                       \
  X(vkCmdPushConstants)                                                                                                                                                                                                    \
  X(vkCmdDraw)                                                                                                                                                                                                             \
  X(vkCmdCopyImageToBuffer)                                                                                                                                                                                                \
  X(vkCmdCopyBufferToImage) X(vkCmdBindDescriptorSets) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets)                     \
    X(vkUpdateDescriptorSets) X(vkCmdPipelineBarrier) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) X(vkQueueSubmit) X(vkQueueWaitIdle)                \
      X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkAllocateMemory)              \
        X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCreateSampler) X(vkDestroySampler)

#define VIO_VK_SWAPCHAIN_FUNCTIONS(X)                                                                                                                                                                                      \
  X(vkCreateSwapchainKHR)                                                                                                                                                                                                  \
  X(vkDestroySwapchainKHR)                                                                                                                                                                                                 \
  X(vkGetSwapchainImagesKHR)                                                                                                                                                                                               \
  X(vkAcquireNextImageKHR)                                                                                                                                                                                                 \
  X(vkQueuePresentKHR)

#define VIO_VK_DECLARE(name) PFN_##name name = nullptr;

// One device, created here or borrowed from the program (G31), with the entry points the renderer
// uses. A borrowed device is never destroyed here; only what this file created is.
struct device_t
{
  PFN_vkGetInstanceProcAddr get_instance = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  std::uint32_t family = 0;
  bool owned = false;
  bool presents = false;
  // A renderer failed on it: none starts on it again (made_device).
  bool spent = false;
  VkPhysicalDeviceMemoryProperties memory{};
  std::string name;

  VIO_VK_INSTANCE_FUNCTIONS(VIO_VK_DECLARE)
  VIO_VK_SURFACE_FUNCTIONS(VIO_VK_DECLARE)
  VIO_VK_DEVICE_FUNCTIONS(VIO_VK_DECLARE)
  VIO_VK_SWAPCHAIN_FUNCTIONS(VIO_VK_DECLARE)

  device_t() = default;
  device_t(const device_t &) = delete;
  device_t &operator=(const device_t &) = delete;
  ~device_t()
  {
    if (!owned)
      return;
    if (device && vkDestroyDevice)
    {
      vkDeviceWaitIdle(device);
      vkDestroyDevice(device, nullptr);
    }
    if (instance && vkDestroyInstance)
      vkDestroyInstance(instance, nullptr);
  }

  bool load_instance(std::string &why)
  {
#define VIO_VK_LOAD_INSTANCE(name)                                                                                                                                                                                         \
  name = reinterpret_cast<PFN_##name>(get_instance(instance, #name));                                                                                                                                                      \
  if (!name)                                                                                                                                                                                                               \
  {                                                                                                                                                                                                                        \
    why = "missing " #name;                                                                                                                                                                                                \
    return false;                                                                                                                                                                                                          \
  }
    VIO_VK_INSTANCE_FUNCTIONS(VIO_VK_LOAD_INSTANCE)
    if (presents)
    {
      VIO_VK_SURFACE_FUNCTIONS(VIO_VK_LOAD_INSTANCE)
    }
#undef VIO_VK_LOAD_INSTANCE
    return true;
  }

  bool load_device(std::string &why)
  {
#define VIO_VK_LOAD_DEVICE(name)                                                                                                                                                                                           \
  name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));                                                                                                                                                 \
  if (!name)                                                                                                                                                                                                               \
  {                                                                                                                                                                                                                        \
    why = "missing " #name;                                                                                                                                                                                                \
    return false;                                                                                                                                                                                                          \
  }
    VIO_VK_DEVICE_FUNCTIONS(VIO_VK_LOAD_DEVICE)
    if (presents)
    {
      VIO_VK_SWAPCHAIN_FUNCTIONS(VIO_VK_LOAD_DEVICE)
    }
#undef VIO_VK_LOAD_DEVICE
    return true;
  }

  [[nodiscard]] std::optional<std::uint32_t> memory_type(std::uint32_t bits, VkMemoryPropertyFlags wanted) const noexcept
  {
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
    {
      if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
        return i;
    }
    return std::nullopt;
  }
};

bool has_extension(std::span<const VkExtensionProperties> available, const char *name)
{
  return std::any_of(available.begin(), available.end(), [name](const VkExtensionProperties &p) { return std::strcmp(p.extensionName, name) == 0; });
}

bool env_flag(const char *name)
{
#if defined(_MSC_VER)
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || !value)
    return false;
  const bool on = value[0] == '1';
  std::free(value);
  return on;
#else
  const char *value = std::getenv(name);
  return value && value[0] == '1';
#endif
}

#if defined(_WIN32)
// VUI_VULKAN_PRESENT=fifo|mailbox|immediate picks the present mode, for comparing them by eye.
VkPresentModeKHR present_mode_asked(VkPresentModeKHR otherwise)
{
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, "VUI_VULKAN_PRESENT") != 0 || !value)
    return otherwise;
  const std::string_view asked(value);
  const VkPresentModeKHR mode = asked == "fifo" ? VK_PRESENT_MODE_FIFO_KHR : asked == "mailbox" ? VK_PRESENT_MODE_MAILBOX_KHR : asked == "immediate" ? VK_PRESENT_MODE_IMMEDIATE_KHR : otherwise;
  std::free(value);
  return mode;
}
#endif

// Create an instance of our own. `surface_extensions` is empty for an offscreen device.
bool create_instance(device_t &d, std::span<const char *const> surface_extensions, std::string &why)
{
  d.get_instance = load_loader();
  if (!d.get_instance)
  {
    why = "no Vulkan loader";
    return false;
  }
  auto create = reinterpret_cast<PFN_vkCreateInstance>(d.get_instance(VK_NULL_HANDLE, "vkCreateInstance"));
  auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(d.get_instance(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
  auto layers = reinterpret_cast<PFN_vkEnumerateInstanceLayerProperties>(d.get_instance(VK_NULL_HANDLE, "vkEnumerateInstanceLayerProperties"));
  if (!create || !enumerate)
  {
    why = "the Vulkan loader has no vkCreateInstance";
    return false;
  }
  std::uint32_t count = 0;
  enumerate(nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> available(count);
  enumerate(nullptr, &count, available.data());

  std::vector<const char *> extensions;
  for (const char *name : surface_extensions)
  {
    if (!has_extension(available, name))
    {
      why = std::string("instance extension missing: ") + name;
      return false;
    }
    extensions.push_back(name);
  }
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  // MoltenVK is a portability implementation and is enumerated only when asked for.
  if (has_extension(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
  {
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
  }
  const char *validation = "VK_LAYER_KHRONOS_validation";
  bool validate = false;
  if (env_flag("VIO_VULKAN_VALIDATION") && layers)
  {
    std::uint32_t layer_count = 0;
    layers(&layer_count, nullptr);
    std::vector<VkLayerProperties> layer_list(layer_count);
    layers(&layer_count, layer_list.data());
    validate = std::any_of(layer_list.begin(), layer_list.end(), [&](const VkLayerProperties &p) { return std::strcmp(p.layerName, validation) == 0; });
  }
  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  application.pApplicationName = "vui";
  application.pEngineName = "vui ui";
  application.apiVersion = VK_API_VERSION_1_0;
  info.pApplicationInfo = &application;
  info.enabledExtensionCount = std::uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  info.enabledLayerCount = validate ? 1 : 0;
  info.ppEnabledLayerNames = validate ? &validation : nullptr;
  if (create(&info, nullptr, &d.instance) != VK_SUCCESS)
  {
    why = "vkCreateInstance failed";
    return false;
  }
  d.owned = true;
  d.presents = !surface_extensions.empty();
  return d.load_instance(why);
}

// Pick a device and a queue family that draws and, when `surface` is given, presents to it.
// Discrete GPUs first, then integrated, then anything else -- lavapipe last.
bool create_device(device_t &d, VkSurfaceKHR surface, std::string &why)
{
  std::uint32_t count = 0;
  d.vkEnumeratePhysicalDevices(d.instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  d.vkEnumeratePhysicalDevices(d.instance, &count, devices.data());
  auto rank = [&](VkPhysicalDevice device)
  {
    VkPhysicalDeviceProperties properties;
    d.vkGetPhysicalDeviceProperties(device, &properties);
    switch (properties.deviceType)
    {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      return 2;
    default:
      return 3;
    }
  };
  std::stable_sort(devices.begin(), devices.end(), [&](VkPhysicalDevice a, VkPhysicalDevice b) { return rank(a) < rank(b); });
  for (auto candidate : devices)
  {
    std::uint32_t families = 0;
    d.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
    std::vector<VkQueueFamilyProperties> properties(families);
    d.vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, properties.data());
    for (std::uint32_t i = 0; i < families; ++i)
    {
      if (!(properties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        continue;
      if (surface)
      {
        VkBool32 present = VK_FALSE;
        d.vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &present);
        if (!present)
          continue;
      }
      d.physical = candidate;
      d.family = i;
      break;
    }
    if (d.physical)
      break;
  }
  if (!d.physical)
  {
    why = surface ? "no Vulkan device can present to this window" : "no Vulkan device draws";
    return false;
  }

  std::uint32_t extension_count = 0;
  d.vkEnumerateDeviceExtensionProperties(d.physical, nullptr, &extension_count, nullptr);
  std::vector<VkExtensionProperties> available(extension_count);
  d.vkEnumerateDeviceExtensionProperties(d.physical, nullptr, &extension_count, available.data());
  std::vector<const char *> extensions;
  if (surface)
  {
    if (!has_extension(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
    {
      why = "the Vulkan device has no VK_KHR_swapchain";
      return false;
    }
    extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  }
  if (has_extension(available, "VK_KHR_portability_subset"))
    extensions.push_back("VK_KHR_portability_subset");

  const float priority = 1.0f;
  VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue_info.queueFamilyIndex = d.family;
  queue_info.queueCount = 1;
  queue_info.pQueuePriorities = &priority;
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue_info;
  info.enabledExtensionCount = std::uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  if (d.vkCreateDevice(d.physical, &info, nullptr, &d.device) != VK_SUCCESS)
  {
    why = "vkCreateDevice failed";
    return false;
  }
  if (!d.load_device(why))
    return false;
  d.vkGetDeviceQueue(d.device, d.family, 0, &d.queue);
  return true;
}

void finish_device(device_t &d)
{
  d.vkGetPhysicalDeviceMemoryProperties(d.physical, &d.memory);
  VkPhysicalDeviceProperties properties;
  d.vkGetPhysicalDeviceProperties(d.physical, &properties);
  d.name = properties.deviceName;
}

// Borrow the program's device (G31): its instance, device and queue, our own everything else.
// `presents` is false offscreen, where the program's device need not have a swapchain.
bool borrow_device(device_t &d, const vulkan_device_t &shared, bool presents, std::string &why)
{
  if (!shared.instance || !shared.physical_device || !shared.device || !shared.queue || !shared.get_instance_proc_addr)
  {
    why = "vulkan_device_t is incomplete";
    return false;
  }
  d.get_instance = reinterpret_cast<PFN_vkGetInstanceProcAddr>(shared.get_instance_proc_addr);
  d.instance = static_cast<VkInstance>(shared.instance);
  d.physical = static_cast<VkPhysicalDevice>(shared.physical_device);
  d.device = static_cast<VkDevice>(shared.device);
  d.queue = static_cast<VkQueue>(shared.queue);
  d.family = shared.queue_family;
  d.owned = false;
  d.presents = presents;
  return d.load_instance(why) && d.load_device(why);
}

// The device this file made for a window, which every other window's renderer then draws on too
// (G111): one instance and one device however many windows a program has, so a window that opens
// while another is shown, as a panel that leaves its window does, makes neither. Each renderer
// borrows it as it would the program's and holds it, and it goes with the last of them. It is also
// what keeps NVIDIA's driver alive on Wayland: of two instances on one connection, the one that
// stays crashes in its next vkAcquireNextImageKHR once the other is destroyed.
std::weak_ptr<device_t> &made_device() noexcept
{
  static std::weak_ptr<device_t> device;
  return device;
}

vulkan_device_t lend(const device_t &d) noexcept
{
  vulkan_device_t lent;
  lent.instance = d.instance;
  lent.physical_device = d.physical;
  lent.device = d.device;
  lent.queue = d.queue;
  lent.queue_family = d.family;
  lent.get_instance_proc_addr = reinterpret_cast<decltype(lent.get_instance_proc_addr)>(d.get_instance);
  return lent;
}

// ---- the pipeline: one render pass, one pipeline, the vertex buffer of prims read per instance.
struct push_t
{
  float origin[2];
  float scale[2];
  float target[2];
  float encode_srgb;
  float zoom;
};
static_assert(sizeof(push_t) == 32);

float to_linear(float c)
{
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

struct buffer_t
{
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void *mapped = nullptr;
  VkDeviceSize capacity = 0;
};

void release(device_t &d, buffer_t &buffer)
{
  if (buffer.mapped)
    d.vkUnmapMemory(d.device, buffer.memory);
  if (buffer.buffer)
    d.vkDestroyBuffer(d.device, buffer.buffer, nullptr);
  if (buffer.memory)
    d.vkFreeMemory(d.device, buffer.memory, nullptr);
  buffer = {};
}

// A host-visible, coherent buffer, mapped for as long as it lives.
bool make_buffer(device_t &d, buffer_t &buffer, VkDeviceSize size, VkBufferUsageFlags usage)
{
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = size;
  info.usage = usage;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (d.vkCreateBuffer(d.device, &info, nullptr, &buffer.buffer) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements;
  d.vkGetBufferMemoryRequirements(d.device, buffer.buffer, &requirements);
  auto type = d.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.allocationSize = requirements.size;
  allocate.memoryTypeIndex = type.value_or(0);
  if (!type || d.vkAllocateMemory(d.device, &allocate, nullptr, &buffer.memory) != VK_SUCCESS)
  {
    release(d, buffer);
    return false;
  }
  d.vkBindBufferMemory(d.device, buffer.buffer, buffer.memory, 0);
  if (d.vkMapMemory(d.device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped) != VK_SUCCESS)
  {
    release(d, buffer);
    return false;
  }
  buffer.capacity = size;
  return true;
}

class pipeline_t
{
public:
  explicit pipeline_t(device_t &d)
    : _d(d)
  {
  }
  pipeline_t(const pipeline_t &) = delete;
  pipeline_t &operator=(const pipeline_t &) = delete;
  // The device is idle by now: its owner has waited for it.
  ~pipeline_t()
  {
    release(_d, _prims);
    for (auto &old : _retired)
      release(_d, old.buffer);
    for (auto &slot : _texture_sets)
    {
      for (auto pool : slot.pools)
        _d.vkDestroyDescriptorPool(_d.device, pool, nullptr);
    }
    destroy(_coverage);
    destroy(_images);
    if (_sampler)
      _d.vkDestroySampler(_d.device, _sampler, nullptr);
    if (_descriptors)
      _d.vkDestroyDescriptorPool(_d.device, _descriptors, nullptr);
    if (_set_layout)
      _d.vkDestroyDescriptorSetLayout(_d.device, _set_layout, nullptr);
    if (_pipeline)
      _d.vkDestroyPipeline(_d.device, _pipeline, nullptr);
    if (_layout)
      _d.vkDestroyPipelineLayout(_d.device, _layout, nullptr);
    if (_pass)
      _d.vkDestroyRenderPass(_d.device, _pass, nullptr);
  }

  bool create(VkFormat format, VkImageLayout final_layout, std::string &why)
  {
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = final_layout;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    // The acquire semaphore is waited at colour output; the image's layout transition must wait too.
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &dependency;
    if (_d.vkCreateRenderPass(_d.device, &pass_info, nullptr, &_pass) != VK_SUCCESS)
    {
      why = "vkCreateRenderPass failed";
      return false;
    }

    // The glyph atlas, read with OpImageFetch and so needing no sampler; the image atlas, sRGB so
    // that what is sampled is linear; and the bilinear sampler images are read with (G55).
    const VkDescriptorSetLayoutBinding binding_info[] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                         {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                         {2, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 3;
    set_info.pBindings = binding_info;
    const VkDescriptorPoolSize pool_sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = pool_sizes;
    if (_d.vkCreateDescriptorSetLayout(_d.device, &set_info, nullptr, &_set_layout) != VK_SUCCESS || _d.vkCreateDescriptorPool(_d.device, &pool_info, nullptr, &_descriptors) != VK_SUCCESS)
    {
      why = "the atlas descriptor could not be made";
      return false;
    }
    VkDescriptorSetAllocateInfo set_allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_allocate.descriptorPool = _descriptors;
    set_allocate.descriptorSetCount = 1;
    set_allocate.pSetLayouts = &_set_layout;
    if (_d.vkAllocateDescriptorSets(_d.device, &set_allocate, &_set) != VK_SUCCESS)
    {
      why = "vkAllocateDescriptorSets failed";
      return false;
    }
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.magFilter = VK_FILTER_LINEAR;
    sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxLod = 0;
    if (_d.vkCreateSampler(_d.device, &sampler_info, nullptr, &_sampler) != VK_SUCCESS)
    {
      why = "vkCreateSampler failed";
      return false;
    }
    VkDescriptorImageInfo sampler_image{_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet sampler_write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    sampler_write.dstSet = _set;
    sampler_write.dstBinding = 2;
    sampler_write.descriptorCount = 1;
    sampler_write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    sampler_write.pImageInfo = &sampler_image;
    _d.vkUpdateDescriptorSets(_d.device, 1, &sampler_write, 0, nullptr);
    _coverage.format = VK_FORMAT_R8_UNORM;
    _coverage.binding = 0;
    _images.format = VK_FORMAT_R8G8B8A8_SRGB;
    _images.binding = 1;

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push_t)};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &_set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    if (_d.vkCreatePipelineLayout(_d.device, &layout_info, nullptr, &_layout) != VK_SUCCESS)
    {
      why = "vkCreatePipelineLayout failed";
      return false;
    }

    auto module = [&](std::span<const std::uint32_t> code)
    {
      VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      info.codeSize = code.size_bytes();
      info.pCode = code.data();
      VkShaderModule made = VK_NULL_HANDLE;
      _d.vkCreateShaderModule(_d.device, &info, nullptr, &made);
      return made;
    };
    VkShaderModule vertex = module(shaders::ui_vertex);
    VkShaderModule fragment = module(shaders::ui_fragment);
    const std::string vertex_entry = entry_point(shaders::ui_vertex);
    const std::string fragment_entry = entry_point(shaders::ui_fragment);
    bool ok = vertex && fragment;
    if (ok)
    {
      VkPipelineShaderStageCreateInfo stages[2]{};
      stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
      stages[0].module = vertex;
      stages[0].pName = vertex_entry.c_str();
      stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      stages[1].module = fragment;
      stages[1].pName = fragment_entry.c_str();

      VkVertexInputBindingDescription binding{0, sizeof(prim_t), VK_VERTEX_INPUT_RATE_INSTANCE};
      const VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(prim_t, x)},      {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(prim_t, radii)},
        {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(prim_t, fill)},   {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(prim_t, border_color)},
        {4, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(prim_t, border_width)}, {5, 0, VK_FORMAT_R32_UINT, offsetof(prim_t, kind)},
      };
      VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
      input.vertexBindingDescriptionCount = 1;
      input.pVertexBindingDescriptions = &binding;
      input.vertexAttributeDescriptionCount = std::uint32_t(std::size(attributes));
      input.pVertexAttributeDescriptions = attributes;
      VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
      assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
      viewport.viewportCount = 1;
      viewport.scissorCount = 1;
      VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
      raster.polygonMode = VK_POLYGON_MODE_FILL;
      raster.cullMode = VK_CULL_MODE_NONE;
      raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
      raster.lineWidth = 1.0f;
      VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      // Premultiplied alpha: the shader multiplies, the blender only composites.
      VkPipelineColorBlendAttachmentState blend{};
      blend.blendEnable = VK_TRUE;
      blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      blend.colorBlendOp = VK_BLEND_OP_ADD;
      blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      blend.alphaBlendOp = VK_BLEND_OP_ADD;
      blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
      VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      blending.attachmentCount = 1;
      blending.pAttachments = &blend;
      const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
      dynamic.dynamicStateCount = 2;
      dynamic.pDynamicStates = dynamic_states;

      VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
      info.stageCount = 2;
      info.pStages = stages;
      info.pVertexInputState = &input;
      info.pInputAssemblyState = &assembly;
      info.pViewportState = &viewport;
      info.pRasterizationState = &raster;
      info.pMultisampleState = &multisample;
      info.pColorBlendState = &blending;
      info.pDynamicState = &dynamic;
      info.layout = _layout;
      info.renderPass = _pass;
      ok = _d.vkCreateGraphicsPipelines(_d.device, VK_NULL_HANDLE, 1, &info, nullptr, &_pipeline) == VK_SUCCESS;
    }
    if (vertex)
      _d.vkDestroyShaderModule(_d.device, vertex, nullptr);
    if (fragment)
      _d.vkDestroyShaderModule(_d.device, fragment, nullptr);
    if (!ok)
      why = "the UI pipeline did not build";
    _format = format;
    return ok;
  }

  // The instance buffer as `list` needs it (G114): the prims of the chunks it does not hold yet
  // are copied into the ranges the store gives them, and the rest are there from the frames
  // before. One buffer for every frame in flight, host-visible, coherent and mapped for good. The
  // GPU may be reading it for a frame not yet finished, so the store gives out a range again only
  // once the frames that drew from it are done, which finished() tells it; and a buffer the store
  // has replaced is kept until the frames that drew from it are. Null when a buffer cannot be made.
  const prim_store_t::plan_t *write_prims(const display_list_t &list)
  {
    const auto &plan = _store.plan(list, _completed);
    std::erase_if(_retired,
                  [&](retired_t &old)
                  {
                    if (old.last > _completed)
                      return false;
                    release(_d, old.buffer);
                    return true;
                  });
    if (plan.fresh || !_prims.buffer)
    {
      if (_prims.buffer)
        _retired.push_back({_prims, plan.frame - 1});
      _prims = {};
      if (!make_buffer(_d, _prims, VkDeviceSize(plan.capacity) * sizeof(prim_t), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT))
      {
        _store.forget();
        return nullptr;
      }
    }
    for (const auto &write : plan.writes)
      std::memcpy(static_cast<std::byte *>(_prims.mapped) + std::size_t(write.first) * sizeof(prim_t), write.prims.data(), write.prims.size_bytes());
    _sent = plan.sent;
    return &plan;
  }

  // Which plan of the store's the last record() was, for the caller to hand to finished() once
  // the GPU is done with the frame it submitted for it. A frame that was not submitted has nothing
  // to report: its plan counts as finished with the next that is.
  [[nodiscard]] std::uint64_t planned() const noexcept
  {
    return _store.frame();
  }
  void finished(std::uint64_t plan) noexcept
  {
    _completed = std::max(_completed, plan);
  }
  // The prims the last record() copied into the buffer.
  [[nodiscard]] std::size_t sent() const noexcept
  {
    return _sent;
  }

  // One of the two atlases on the GPU: the glyph atlas (one byte a texel) or the image atlas (four).
  struct texture_t
  {
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::uint32_t binding = 0;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkExtent2D extent{};
    // In SHADER_READ_ONLY_OPTIMAL, i.e. written at least once.
    bool ready = false;
    // Holds generation `generation` with every dirty rectangle since applied.
    bool current = false;
    std::uint64_t generation = 0;
  };

  // What of an atlas the next frame must upload, and from where in the staging buffer.
  struct upload_t
  {
    rect_t region;
    VkDeviceSize offset = 0;
    VkDeviceSize bytes = 0;
    bool empty = false;
  };

  // The atlas's image as `view` needs it, made again if it grew, and what to upload into it.
  bool plan(texture_t &t, const atlas_view_t &view, upload_t &up)
  {
    up.empty = view.extent.width <= 0 || view.extent.height <= 0 || view.pixels.empty();
    const VkExtent2D wanted = up.empty ? VkExtent2D{1, 1} : VkExtent2D{std::uint32_t(view.extent.width), std::uint32_t(view.extent.height)};
    bool whole = !t.current || view.generation != t.generation;
    if (!t.image || wanted.width != t.extent.width || wanted.height != t.extent.height)
    {
      // Replaced only when it grows, which is rare: waiting for the GPU to finish with the old
      // one is simpler than keeping it alive per frame.
      if (t.image)
        _d.vkDeviceWaitIdle(_d.device);
      destroy(t);
      if (!create(t, wanted))
        return false;
      whole = true;
    }
    up.region = whole ? rect_t{0, 0, int(wanted.width), int(wanted.height)} : view.dirty;
    up.bytes = up.region.width > 0 && up.region.height > 0 ? VkDeviceSize(up.region.width) * up.region.height * std::max(view.bytes_per_texel, 1) : 0;
    return true;
  }

  // Records the copy of what changed, through `staging`, which belongs to the frame and is free once
  // its fence is. Called outside a render pass.
  void upload(texture_t &t, VkCommandBuffer cmd, buffer_t &staging, const atlas_view_t &view, const upload_t &up)
  {
    if (up.bytes == 0)
      return;
    const auto texel = std::size_t(std::max(view.bytes_per_texel, 1));
    auto *out = static_cast<std::uint8_t *>(staging.mapped) + up.offset;
    const auto &region = up.region;
    if (up.empty)
      std::memset(out, 0, std::size_t(up.bytes));
    else
    {
      for (int row = 0; row < region.height; ++row)
        std::memcpy(out + std::size_t(row) * region.width * texel, &view.pixels[(std::size_t(region.y + row) * view.extent.width + region.x) * texel], std::size_t(region.width) * texel);
    }

    VkImageMemoryBarrier to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_copy.oldLayout = t.ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_copy.srcAccessMask = 0;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = t.image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // The previous frame may still be reading it: a barrier's first scope is everything submitted
    // to this queue before it, so waiting on the fragment stage covers that frame too.
    const VkPipelineStageFlags after = t.ready ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    _d.vkCmdPipelineBarrier(cmd, after, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
    VkBufferImageCopy copy{};
    copy.bufferOffset = up.offset;
    copy.bufferRowLength = std::uint32_t(region.width);
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {region.x, region.y, 0};
    copy.imageExtent = {std::uint32_t(region.width), std::uint32_t(region.height), 1};
    _d.vkCmdCopyBufferToImage(cmd, staging.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    VkImageMemoryBarrier to_read = to_copy;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    // Waits on every stage, not only transfer, which ought to be enough: on the RX 5700 XT, with a
    // frame still in flight, a copy whose rows were not 4-byte aligned was not there when this
    // frame's fragments read it. Waiting on all commands, waiting for idle, or aligning the copy
    // each fixed it; this costs nothing measurable, since it runs only on frames that upload (G39).
    _d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_read);
    t.ready = true;
    t.current = true;
    t.generation = view.generation;
  }

  // Both atlases as the next frame needs them, through one staging buffer: each upload has its own
  // part of it, since both copies run after everything is written.
  bool prepare_atlases(VkCommandBuffer cmd, buffer_t &staging, const display_list_t &list)
  {
    upload_t coverage, images;
    if (!plan(_coverage, list.atlas, coverage) || !plan(_images, list.images, images))
      return false;
    // The image part starts on a 16-byte boundary, which suits every texel size a copy can have.
    images.offset = (coverage.bytes + 15) & ~VkDeviceSize(15);
    const VkDeviceSize bytes = images.offset + images.bytes;
    if (bytes > 0 && staging.capacity < bytes)
    {
      release(_d, staging);
      VkDeviceSize capacity = 64 * 1024;
      while (capacity < bytes)
        capacity *= 2;
      if (!make_buffer(_d, staging, capacity, VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
        return false;
    }
    upload(_coverage, cmd, staging, list.atlas, coverage);
    upload(_images, cmd, staging, list.images, images);
    return true;
  }

  // A frame was skipped, so a dirty rectangle went by unseen: upload the whole atlases next time.
  void forget_atlas() noexcept
  {
    _coverage.current = false;
    _images.current = false;
  }

  // Record one frame: the atlas's changes, a clear, then one instanced draw per run with the run's
  // origin pushed. `slot` names the frame in flight it is recorded for; the caller records a slot
  // only once the GPU has finished the last frame recorded for it.
  bool record(VkCommandBuffer cmd, VkFramebuffer framebuffer, VkExtent2D extent, buffer_t &staging, const display_list_t &list, bool encode_srgb, std::size_t slot)
  {
    _sent = 0;
    const auto *plan = write_prims(list);
    if (!plan)
      return false;
    if (_texture_sets.size() <= slot)
      _texture_sets.resize(slot + 1);
    auto &shown_sets = _texture_sets[slot];
    // The frame that last used this slot is done: its textures may go, and its sets be written again.
    shown_sets.views.clear();
    shown_sets.keep.clear();
    if (!prepare_atlases(cmd, staging, list))
      return false;
    const auto &bg = list.background;
    VkClearValue clear{};
    if (encode_srgb)
      clear.color = {{bg.r, bg.g, bg.b, bg.a}};
    else
      clear.color = {{to_linear(bg.r), to_linear(bg.g), to_linear(bg.b), bg.a}};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = _pass;
    begin.framebuffer = framebuffer;
    begin.renderArea.extent = extent;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    _d.vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    if (!list.runs.empty())
    {
      _d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, _pipeline);
      _d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &_set, 0, nullptr);
      VkViewport viewport{0, 0, float(extent.width), float(extent.height), 0, 1};
      VkRect2D scissor{{0, 0}, extent};
      _d.vkCmdSetViewport(cmd, 0, 1, &viewport);
      _d.vkCmdSetScissor(cmd, 0, 1, &scissor);
      VkDeviceSize offset = 0;
      _d.vkCmdBindVertexBuffers(cmd, 0, 1, &_prims.buffer, &offset);
      push_t push{};
      push.scale[0] = list.logical.width > 0 ? float(extent.width) / float(list.logical.width) : list.scale;
      push.scale[1] = list.logical.height > 0 ? float(extent.height) / float(list.logical.height) : list.scale;
      push.target[0] = float(extent.width);
      push.target[1] = float(extent.height);
      push.encode_srgb = encode_srgb ? 1.0f : 0.0f;
      const auto stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      _d.vkCmdPushConstants(cmd, _layout, stages, 0, sizeof(push), &push);
      VkRect2D current = scissor;
      for (std::size_t i = 0; i < list.runs.size(); ++i)
      {
        const auto &run = list.runs[i];
        // Where the run's prims are in the buffer; nowhere for an empty run.
        const std::uint32_t first = plan->firsts[i];
        // A clipping box's cut, in pixels and inside the framebuffer (G50).
        const float x0 = std::clamp(std::floor(run.clip[0] * push.scale[0]), 0.0f, float(extent.width));
        const float y0 = std::clamp(std::floor(run.clip[1] * push.scale[1]), 0.0f, float(extent.height));
        const float x1 = std::clamp(std::ceil(run.clip[2] * push.scale[0]), 0.0f, float(extent.width));
        const float y1 = std::clamp(std::ceil(run.clip[3] * push.scale[1]), 0.0f, float(extent.height));
        if (x1 <= x0 || y1 <= y0 || first == prim_store_t::not_drawn)
          continue;
        // A texture of the program's own takes the image atlas's place for its draw (G107). One that
        // is not this renderer's to read is not drawn.
        const VkDescriptorSet shown = run.texture != 0 ? texture_set(shown_sets, list, run) : VK_NULL_HANDLE;
        if (run.texture != 0 && !shown)
          continue;
        const VkRect2D cut{{std::int32_t(x0), std::int32_t(y0)}, {std::uint32_t(x1 - x0), std::uint32_t(y1 - y0)}};
        if (cut.offset.x != current.offset.x || cut.offset.y != current.offset.y || cut.extent.width != current.extent.width || cut.extent.height != current.extent.height)
        {
          _d.vkCmdSetScissor(cmd, 0, 1, &cut);
          current = cut;
        }
        push.origin[0] = run.x;
        push.origin[1] = run.y;
        push.zoom = run.scale;
        _d.vkCmdPushConstants(cmd, _layout, stages, 0, sizeof(push), &push);
        if (shown)
          _d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &shown, 0, nullptr);
        _d.vkCmdDraw(cmd, 6, run.count, 0, first);
        if (shown)
          _d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &_set, 0, nullptr);
      }
    }
    _d.vkCmdEndRenderPass(cmd);
    return true;
  }

  [[nodiscard]] VkRenderPass pass() const noexcept
  {
    return _pass;
  }
  [[nodiscard]] VkFormat format() const noexcept
  {
    return _format;
  }

private:
  // The descriptor sets that bind the program's textures (G107), one group per frame in flight. A
  // group is touched only while its slot is recorded, which is after the GPU finished the frame
  // that last used it, so none of its sets is in use: each frame writes the sets it needs afresh,
  // binding 0 included, which also makes them follow the glyph atlas when it is made again. The
  // sets are kept from frame to frame, and the pools grow to the most textures one frame showed.
  struct texture_sets_t
  {
    std::vector<VkDescriptorPool> pools;
    std::vector<VkDescriptorSet> sets;
    // What this frame shows, sets[i] binding views[i], and what the frame holds until it is done.
    std::vector<VkImageView> views;
    std::vector<std::shared_ptr<const void>> keep;
  };

  static VkImageView image_view(const void *handle) noexcept
  {
    // A non-dispatchable handle is 64 bits everywhere, a pointer only on 64-bit hosts.
    const std::uint64_t bits = std::uint64_t(reinterpret_cast<std::uintptr_t>(handle));
    VkImageView view = VK_NULL_HANDLE;
    static_assert(sizeof(view) == sizeof(bits));
    std::memcpy(&view, &bits, sizeof(view));
    return view;
  }

  // The set a texture run draws with, or null when it is not this renderer's to draw: one made for
  // another API, or any at all while the renderer draws on a device of its own, which cannot have
  // made the program's view.
  VkDescriptorSet texture_set(texture_sets_t &group, const display_list_t &list, const run_t &run)
  {
    if (_d.owned || run.texture == 0 || run.texture > list.textures.size())
      return VK_NULL_HANDLE;
    const auto &texture = list.textures[run.texture - 1];
    if (texture.api != render_api_t::vulkan || !texture.handle)
      return VK_NULL_HANDLE;
    const VkImageView view = image_view(texture.handle);
    for (std::size_t i = 0; i < group.views.size(); ++i)
    {
      if (group.views[i] == view)
        return group.sets[i];
    }
    if (group.views.size() == group.sets.size() && !grow(group))
      return VK_NULL_HANDLE;
    const VkDescriptorSet set = group.sets[group.views.size()];
    const VkDescriptorImageInfo coverage{VK_NULL_HANDLE, _coverage.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo shown{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    const VkDescriptorImageInfo sampler{_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet writes[3]{};
    const VkDescriptorImageInfo *infos[3] = {&coverage, &shown, &sampler};
    for (std::uint32_t i = 0; i < 3; ++i)
    {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = set;
      writes[i].dstBinding = i;
      writes[i].descriptorCount = 1;
      writes[i].descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
      writes[i].pImageInfo = infos[i];
    }
    _d.vkUpdateDescriptorSets(_d.device, 3, writes, 0, nullptr);
    group.views.push_back(view);
    if (texture.keep)
      group.keep.push_back(texture.keep);
    return set;
  }

  // Twice the sets, from a new pool the size of all before it: sets are never freed one by one.
  bool grow(texture_sets_t &group)
  {
    const std::uint32_t count = std::max<std::uint32_t>(4, std::uint32_t(group.sets.size()));
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2 * count}, {VK_DESCRIPTOR_TYPE_SAMPLER, count}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = count;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (_d.vkCreateDescriptorPool(_d.device, &pool_info, nullptr, &pool) != VK_SUCCESS)
      return false;
    group.pools.push_back(pool);
    const std::vector<VkDescriptorSetLayout> layouts(count, _set_layout);
    std::vector<VkDescriptorSet> made(count);
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = pool;
    allocate.descriptorSetCount = count;
    allocate.pSetLayouts = layouts.data();
    if (_d.vkAllocateDescriptorSets(_d.device, &allocate, made.data()) != VK_SUCCESS)
      return false;
    group.sets.insert(group.sets.end(), made.begin(), made.end());
    return true;
  }

  bool create(texture_t &t, VkExtent2D extent)
  {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = t.format;
    info.extent = {extent.width, extent.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (_d.vkCreateImage(_d.device, &info, nullptr, &t.image) != VK_SUCCESS)
      return false;
    VkMemoryRequirements requirements;
    _d.vkGetImageMemoryRequirements(_d.device, t.image, &requirements);
    auto type = _d.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type)
      type = _d.memory_type(requirements.memoryTypeBits, 0);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type.value_or(0);
    if (!type || _d.vkAllocateMemory(_d.device, &allocate, nullptr, &t.memory) != VK_SUCCESS)
      return false;
    _d.vkBindImageMemory(_d.device, t.image, t.memory, 0);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = t.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = t.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (_d.vkCreateImageView(_d.device, &view_info, nullptr, &t.view) != VK_SUCCESS)
      return false;
    VkDescriptorImageInfo image_info{VK_NULL_HANDLE, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = _set;
    write.dstBinding = t.binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    write.pImageInfo = &image_info;
    _d.vkUpdateDescriptorSets(_d.device, 1, &write, 0, nullptr);
    t.extent = extent;
    t.ready = false;
    return true;
  }

  void destroy(texture_t &t)
  {
    if (t.view)
      _d.vkDestroyImageView(_d.device, t.view, nullptr);
    if (t.image)
      _d.vkDestroyImage(_d.device, t.image, nullptr);
    if (t.memory)
      _d.vkFreeMemory(_d.device, t.memory, nullptr);
    t.view = VK_NULL_HANDLE;
    t.image = VK_NULL_HANDLE;
    t.memory = VK_NULL_HANDLE;
    t.extent = {};
    t.ready = false;
  }

  // The name in the module's first OpEntryPoint: glslang writes "main", slangc may keep the
  // function's own name, and reading it means neither has to be configured to match.
  static std::string entry_point(std::span<const std::uint32_t> code)
  {
    std::size_t i = 5;
    while (i < code.size())
    {
      const std::uint32_t count = code[i] >> 16;
      const std::uint32_t opcode = code[i] & 0xffff;
      if (count == 0)
        break;
      if (opcode == 15 && count > 3)
        return std::string(reinterpret_cast<const char *>(&code[i + 3]));
      i += count;
    }
    return "main";
  }

  device_t &_d;
  VkRenderPass _pass = VK_NULL_HANDLE;
  VkPipelineLayout _layout = VK_NULL_HANDLE;
  VkPipeline _pipeline = VK_NULL_HANDLE;
  VkFormat _format = VK_FORMAT_UNDEFINED;
  VkDescriptorSetLayout _set_layout = VK_NULL_HANDLE;
  VkDescriptorPool _descriptors = VK_NULL_HANDLE;
  VkDescriptorSet _set = VK_NULL_HANDLE;
  VkSampler _sampler = VK_NULL_HANDLE;
  texture_t _coverage;
  texture_t _images;
  std::vector<texture_sets_t> _texture_sets;
  // The prims, and where each chunk's are in them (G114).
  prim_store_t _store;
  buffer_t _prims;
  // The last plan of the store's whose frame the GPU has finished.
  std::uint64_t _completed = 0;
  std::size_t _sent = 0;
  // Buffers the store has replaced, each until the last plan that drew from it has finished.
  struct retired_t
  {
    buffer_t buffer;
    std::uint64_t last = 0;
  };
  std::vector<retired_t> _retired;
};

bool is_srgb(VkFormat format)
{
  return format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

// ---- the window renderer: a swapchain, two frames in flight.
class vulkan_renderer_t final : public renderer_t
{
public:
  vulkan_renderer_t() = default;
  vulkan_renderer_t(const vulkan_renderer_t &) = delete;
  vulkan_renderer_t &operator=(const vulkan_renderer_t &) = delete;
  ~vulkan_renderer_t() override
  {
    if (_d.device)
      _d.vkDeviceWaitIdle(_d.device);
    destroy_swapchain();
    for (auto &frame : _frames)
    {
      release(_d, frame.staging);
      if (frame.acquired)
        _d.vkDestroySemaphore(_d.device, frame.acquired, nullptr);
      if (frame.fence)
        _d.vkDestroyFence(_d.device, frame.fence, nullptr);
    }
    if (_pool)
      _d.vkDestroyCommandPool(_d.device, _pool, nullptr);
    _pipeline.reset();
    if (_surface && _d.vkDestroySurfaceKHR)
      _d.vkDestroySurfaceKHR(_d.instance, _surface, nullptr);
  }

  bool open(window_t &window, const std::optional<vulkan_device_t> &shared, std::string &why)
  {
    if (shared)
    {
      if (!borrow_device(_d, *shared, true, why))
        return false;
      auto surface = vulkan::create_surface(window, _d.instance, reinterpret_cast<vulkan::get_instance_proc_addr_t>(_d.get_instance));
      if (!surface)
      {
        why = "vkCreate*SurfaceKHR failed: " + surface.error().msg;
        return false;
      }
      _surface = reinterpret_cast<VkSurfaceKHR>(*surface);
      VkBool32 present = VK_FALSE;
      _d.vkGetPhysicalDeviceSurfaceSupportKHR(_d.physical, _d.family, _surface, &present);
      if (!present)
      {
        why = "the program's queue family cannot present to this window";
        return false;
      }
    }
    else if (!join(window) && !make(window, why))
      return false;
    finish_device(_d);

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = _d.family;
    if (_d.vkCreateCommandPool(_d.device, &pool_info, nullptr, &_pool) != VK_SUCCESS)
    {
      why = "vkCreateCommandPool failed";
      return false;
    }
    for (auto &frame : _frames)
    {
      VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      allocate.commandPool = _pool;
      allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocate.commandBufferCount = 1;
      VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      if (_d.vkAllocateCommandBuffers(_d.device, &allocate, &frame.cmd) != VK_SUCCESS || _d.vkCreateSemaphore(_d.device, &semaphore, nullptr, &frame.acquired) != VK_SUCCESS ||
          _d.vkCreateFence(_d.device, &fence, nullptr, &frame.fence) != VK_SUCCESS)
      {
        why = "per-frame Vulkan objects could not be made";
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] std::string describe() const override
  {
    return "vulkan: " + _d.name;
  }
  [[nodiscard]] bool keeps_chunks() const noexcept override
  {
    return true;
  }
  [[nodiscard]] std::size_t sent() const noexcept override
  {
    return _pipeline ? _pipeline->sent() : 0;
  }
  [[nodiscard]] std::chrono::nanoseconds presenting() const noexcept override
  {
    return _presenting;
  }
  [[nodiscard]] bool presented() const noexcept override
  {
    return _presented;
  }

  bool render(const display_list_t &list) override
  {
    _presenting = {};
    _presented = false;
    if (draw(list))
      return true;
    // Whatever went wrong may be the device's: the renderer that replaces this one, and any after
    // it, starts on a new one.
    if (_made)
      _made->spent = true;
    return false;
  }

private:
  // On the device this file made for another window, if there is one and it presents to this one.
  bool join(window_t &window)
  {
    auto made = made_device().lock();
    if (!made || made->spent)
      return false;
    auto surface = vulkan::create_surface(window, made->instance, reinterpret_cast<vulkan::get_instance_proc_addr_t>(made->get_instance));
    if (!surface)
      return false;
    const auto raw = reinterpret_cast<VkSurfaceKHR>(*surface);
    VkBool32 present = VK_FALSE;
    made->vkGetPhysicalDeviceSurfaceSupportKHR(made->physical, made->family, raw, &present);
    std::string ignored;
    if (!present || !borrow_device(_d, lend(*made), true, ignored))
    {
      made->vkDestroySurfaceKHR(made->instance, raw, nullptr);
      return false;
    }
    _surface = raw;
    _made = std::move(made);
    return true;
  }

  // A device of this file's own, picked for this window, and from now on every other window's.
  bool make(window_t &window, std::string &why)
  {
    const auto extensions = vulkan::required_instance_extensions(window.native().platform);
    auto made = std::make_shared<device_t>();
    if (!create_instance(*made, extensions, why))
      return false;
    auto surface = vulkan::create_surface(window, made->instance, reinterpret_cast<vulkan::get_instance_proc_addr_t>(made->get_instance));
    if (!surface)
    {
      why = "vkCreate*SurfaceKHR failed: " + surface.error().msg;
      return false;
    }
    const auto raw = reinterpret_cast<VkSurfaceKHR>(*surface);
    if (!create_device(*made, raw, why) || !borrow_device(_d, lend(*made), true, why))
    {
      made->vkDestroySurfaceKHR(made->instance, raw, nullptr);
      return false;
    }
    _surface = raw;
    made_device() = made;
    _made = std::move(made);
    return true;
  }

  bool draw(const display_list_t &list)
  {
    // Whatever path leaves without recording a frame has not uploaded the atlas's changes.
    struct skipped_t
    {
      vulkan_renderer_t &self;
      bool recorded = false;
      ~skipped_t()
      {
        if (!recorded && self._pipeline)
          self._pipeline->forget_atlas();
      }
    } skipped{*this};
    if (list.framebuffer.width <= 0 || list.framebuffer.height <= 0)
      return true;
    for (int attempt = 0; attempt < 2; ++attempt)
    {
      if (!_swapchain || _stale || _wanted.width != list.framebuffer.width || _wanted.height != list.framebuffer.height)
      {
        _wanted = list.framebuffer;
        if (!create_swapchain())
          return !_lost;
        if (!_swapchain)
          return true; // minimised: nothing to draw into
      }
      auto &frame = _frames[_index];
      // Waiting for the frame before last, and for an image to draw into, is waiting for the
      // display, as presenting is.
      const auto waiting = std::chrono::steady_clock::now();
      _d.vkWaitForFences(_d.device, 1, &frame.fence, VK_TRUE, UINT64_MAX);
      // The frame this slot was last submitted for is done, and with it every range of the prim
      // buffer that it and the frames before it were the last to draw from.
      _pipeline->finished(frame.planned);
      std::uint32_t image = 0;
      const VkResult acquired = _d.vkAcquireNextImageKHR(_d.device, _swapchain, UINT64_MAX, frame.acquired, VK_NULL_HANDLE, &image);
      _presenting += std::chrono::steady_clock::now() - waiting;
      if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
      {
        _stale = true;
        continue;
      }
      if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
        return false;
      _d.vkResetFences(_d.device, 1, &frame.fence);

      VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      _d.vkBeginCommandBuffer(frame.cmd, &begin);
      skipped.recorded = _pipeline->record(frame.cmd, _framebuffers[image], _extent, frame.staging, list, !is_srgb(_pipeline->format()), _index);
      _d.vkEndCommandBuffer(frame.cmd);
      if (!skipped.recorded)
        return false;

      const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      submit.waitSemaphoreCount = 1;
      submit.pWaitSemaphores = &frame.acquired;
      submit.pWaitDstStageMask = &wait_stage;
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &frame.cmd;
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores = &_rendered[image];
      if (_d.vkQueueSubmit(_d.queue, 1, &submit, frame.fence) != VK_SUCCESS)
        return false;
      frame.planned = _pipeline->planned();
      VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      present.waitSemaphoreCount = 1;
      present.pWaitSemaphores = &_rendered[image];
      present.swapchainCount = 1;
      present.pSwapchains = &_swapchain;
      present.pImageIndices = &image;
      const auto presenting = std::chrono::steady_clock::now();
      const VkResult presented = _d.vkQueuePresentKHR(_d.queue, &present);
      _presenting += std::chrono::steady_clock::now() - presenting;
      _index = (_index + 1) % _frames.size();
      if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR)
        _stale = true;
      else if (presented != VK_SUCCESS)
        return false;
      // Out of date, the image was not shown.
      _presented = presented != VK_ERROR_OUT_OF_DATE_KHR;
      return true;
    }
    return true;
  }

private:
  struct frame_slot_t
  {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    buffer_t staging;
    // The plan of the prim store's that the frame last submitted from this slot drew (G114).
    std::uint64_t planned = 0;
  };

  // Returns false only on a failure that ends the renderer (`_lost`); a surface with no area leaves
  // `_swapchain` null and succeeds.
  bool create_swapchain()
  {
    _d.vkDeviceWaitIdle(_d.device);
    _stale = false;
    VkSurfaceCapabilitiesKHR caps;
    if (_d.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(_d.physical, _surface, &caps) != VK_SUCCESS)
      return lose();
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu)
    {
      extent.width = std::clamp(std::uint32_t(_wanted.width), caps.minImageExtent.width, caps.maxImageExtent.width);
      extent.height = std::clamp(std::uint32_t(_wanted.height), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0)
    {
      destroy_swapchain();
      return true;
    }

    std::uint32_t count = 0;
    _d.vkGetPhysicalDeviceSurfaceFormatsKHR(_d.physical, _surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    _d.vkGetPhysicalDeviceSurfaceFormatsKHR(_d.physical, _surface, &count, formats.data());
    if (formats.empty())
      return lose();
    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto &format : formats)
    {
      if (is_srgb(format.format) && format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
      {
        chosen = format;
        break;
      }
    }

    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface = _surface;
    info.minImageCount = caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
    info.imageFormat = chosen.format;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (auto bit : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
    {
      if (caps.supportedCompositeAlpha & bit)
      {
        info.compositeAlpha = bit;
        break;
      }
    }
    // FIFO is the one mode every implementation has. It is also a queue: of two frames presented
    // between the same two refreshes the newer waits a refresh behind the older, and every frame
    // after it stays that refresh late until drawing pauses. Frames are paced by the window layer,
    // so nothing needs the queue to hold them back; with a mailbox the newest frame replaces the
    // one waiting instead (G96). On Windows only so far, the one place it has been tried.
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
#if defined(_WIN32)
    {
      std::uint32_t mode_count = 0;
      _d.vkGetPhysicalDeviceSurfacePresentModesKHR(_d.physical, _surface, &mode_count, nullptr);
      std::vector<VkPresentModeKHR> modes(mode_count);
      _d.vkGetPhysicalDeviceSurfacePresentModesKHR(_d.physical, _surface, &mode_count, modes.data());
      modes.resize(mode_count);
      const VkPresentModeKHR wanted = present_mode_asked(VK_PRESENT_MODE_MAILBOX_KHR);
      if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
        info.presentMode = wanted;
    }
#endif
    info.clipped = VK_TRUE;
    info.oldSwapchain = _swapchain;
    VkSwapchainKHR made = VK_NULL_HANDLE;
    if (_d.vkCreateSwapchainKHR(_d.device, &info, nullptr, &made) != VK_SUCCESS)
      return lose();
    destroy_swapchain();
    _swapchain = made;
    _extent = extent;

    if (!_pipeline || _pipeline->format() != chosen.format)
    {
      _pipeline.reset();
      _pipeline = std::make_unique<pipeline_t>(_d);
      std::string why;
      if (!_pipeline->create(chosen.format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, why))
        return lose();
    }

    _d.vkGetSwapchainImagesKHR(_d.device, _swapchain, &count, nullptr);
    _images.resize(count);
    _d.vkGetSwapchainImagesKHR(_d.device, _swapchain, &count, _images.data());
    for (auto image : _images)
    {
      VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      view_info.image = image;
      view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view_info.format = chosen.format;
      view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView view = VK_NULL_HANDLE;
      if (_d.vkCreateImageView(_d.device, &view_info, nullptr, &view) != VK_SUCCESS)
        return lose();
      _views.push_back(view);
      VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      fb_info.renderPass = _pipeline->pass();
      fb_info.attachmentCount = 1;
      fb_info.pAttachments = &view;
      fb_info.width = extent.width;
      fb_info.height = extent.height;
      fb_info.layers = 1;
      VkFramebuffer framebuffer = VK_NULL_HANDLE;
      if (_d.vkCreateFramebuffer(_d.device, &fb_info, nullptr, &framebuffer) != VK_SUCCESS)
        return lose();
      _framebuffers.push_back(framebuffer);
      // One per image: a semaphore a present still waits on must not be signalled again.
      VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      VkSemaphore rendered = VK_NULL_HANDLE;
      if (_d.vkCreateSemaphore(_d.device, &semaphore, nullptr, &rendered) != VK_SUCCESS)
        return lose();
      _rendered.push_back(rendered);
    }
    return true;
  }

  bool lose()
  {
    _lost = true;
    return false;
  }

  void destroy_swapchain()
  {
    for (auto framebuffer : _framebuffers)
      _d.vkDestroyFramebuffer(_d.device, framebuffer, nullptr);
    for (auto view : _views)
      _d.vkDestroyImageView(_d.device, view, nullptr);
    for (auto semaphore : _rendered)
      _d.vkDestroySemaphore(_d.device, semaphore, nullptr);
    _framebuffers.clear();
    _views.clear();
    _rendered.clear();
    _images.clear();
    if (_swapchain)
      _d.vkDestroySwapchainKHR(_d.device, _swapchain, nullptr);
    _swapchain = VK_NULL_HANDLE;
  }

  // Declared first, destroyed last: everything below is made from it. `_made` is the device this
  // file made, which `_d` then borrows, and is empty on a device of the program's.
  std::shared_ptr<device_t> _made;
  device_t _d;
  VkSurfaceKHR _surface = VK_NULL_HANDLE;
  VkCommandPool _pool = VK_NULL_HANDLE;
  std::unique_ptr<pipeline_t> _pipeline;
  std::array<frame_slot_t, 2> _frames{};
  std::chrono::nanoseconds _presenting{0};
  bool _presented = false;
  std::size_t _index = 0;
  VkSwapchainKHR _swapchain = VK_NULL_HANDLE;
  VkExtent2D _extent{};
  extent_t _wanted;
  bool _stale = false;
  bool _lost = false;
  std::vector<VkImage> _images;
  std::vector<VkImageView> _views;
  std::vector<VkFramebuffer> _framebuffers;
  std::vector<VkSemaphore> _rendered;
};
} // namespace

std::unique_ptr<renderer_t> make_vulkan_renderer(window_t &window, const std::optional<vulkan_device_t> &shared, std::string &why)
{
  if (std::size(shaders::ui_vertex) < 5 || std::size(shaders::ui_fragment) < 5)
  {
    why = "the UI shaders have not been generated";
    return nullptr;
  }
  auto renderer = std::make_unique<vulkan_renderer_t>();
  if (!renderer->open(window, shared, why))
    return nullptr;
  return renderer;
}

// Render display lists one after another into an image of our own, through one pipeline as a window
// renderer would, and read back the last: no window, no surface, which is what lets the pipeline be
// tested headless on lavapipe. With `shared` it draws on the program's device, so a list can show
// textures made on it (G107).
std::optional<offscreen_image_t> render_offscreen_vulkan(std::span<const display_list_t> lists, std::string &why, const vulkan_device_t *shared)
{
  if (lists.empty() || lists.back().framebuffer.width <= 0 || lists.back().framebuffer.height <= 0)
  {
    why = "empty framebuffer";
    return std::nullopt;
  }
  const display_list_t &list = lists.back();
  for (const auto &each : lists)
  {
    if (each.framebuffer != list.framebuffer)
    {
      why = "the lists differ in size";
      return std::nullopt;
    }
  }
  device_t d;
  if (shared ? !borrow_device(d, *shared, false, why) : (!create_instance(d, {}, why) || !create_device(d, VK_NULL_HANDLE, why)))
    return std::nullopt;
  finish_device(d);

  const VkFormat format = VK_FORMAT_R8G8B8A8_SRGB;
  const VkExtent2D extent{std::uint32_t(list.framebuffer.width), std::uint32_t(list.framebuffer.height)};
  pipeline_t pipeline(d);
  if (!pipeline.create(format, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, why))
    return std::nullopt;

  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory image_memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFramebuffer framebuffer = VK_NULL_HANDLE;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  buffer_t staging;
  buffer_t readback;
  std::optional<offscreen_image_t> result;
  [&]
  {
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {extent.width, extent.height, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (d.vkCreateImage(d.device, &image_info, nullptr, &image) != VK_SUCCESS)
    {
      why = "vkCreateImage failed";
      return;
    }
    VkMemoryRequirements requirements;
    d.vkGetImageMemoryRequirements(d.device, image, &requirements);
    auto type = d.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type)
      type = d.memory_type(requirements.memoryTypeBits, 0);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type.value_or(0);
    if (!type || d.vkAllocateMemory(d.device, &allocate, nullptr, &image_memory) != VK_SUCCESS)
    {
      why = "no memory for the offscreen image";
      return;
    }
    d.vkBindImageMemory(d.device, image, image_memory, 0);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    d.vkCreateImageView(d.device, &view_info, nullptr, &view);
    VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb_info.renderPass = pipeline.pass();
    fb_info.attachmentCount = 1;
    fb_info.pAttachments = &view;
    fb_info.width = extent.width;
    fb_info.height = extent.height;
    fb_info.layers = 1;
    d.vkCreateFramebuffer(d.device, &fb_info, nullptr, &framebuffer);

    const VkDeviceSize bytes = VkDeviceSize(extent.width) * extent.height * 4;
    if (!make_buffer(d, readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT))
    {
      why = "buffers could not be made";
      return;
    }

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = d.family;
    d.vkCreateCommandPool(d.device, &pool_info, nullptr, &pool);
    VkCommandBufferAllocateInfo allocate_cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_cmd.commandPool = pool;
    allocate_cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate_cmd.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    d.vkAllocateCommandBuffers(d.device, &allocate_cmd, &cmd);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    d.vkCreateFence(d.device, &fence_info, nullptr, &fence);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    // Every list but the last is drawn and waited for, so the atlas sees each one's dirty rectangle.
    for (std::size_t i = 0; i + 1 < lists.size(); ++i)
    {
      d.vkBeginCommandBuffer(cmd, &begin);
      if (!pipeline.record(cmd, framebuffer, extent, staging, lists[i], false, 0))
      {
        why = "an earlier frame could not be recorded";
        return;
      }
      d.vkEndCommandBuffer(cmd);
      if (d.vkQueueSubmit(d.queue, 1, &submit, fence) != VK_SUCCESS)
      {
        why = "vkQueueSubmit failed";
        return;
      }
      d.vkWaitForFences(d.device, 1, &fence, VK_TRUE, UINT64_MAX);
      d.vkResetFences(d.device, 1, &fence);
      // Done, so the next list may write over what only this one drew from.
      pipeline.finished(pipeline.planned());
    }
    d.vkBeginCommandBuffer(cmd, &begin);
    if (!pipeline.record(cmd, framebuffer, extent, staging, list, false, 0))
    {
      why = "the frame could not be recorded";
      return;
    }
    // The pass leaves the image in TRANSFER_SRC_OPTIMAL, but its implicit dependency to what follows
    // makes no writes visible to a transfer: the copy needs its own barrier, and the host read
    // after the fence another.
    VkMemoryBarrier rendered{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    rendered.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    rendered.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &rendered, 0, nullptr, 0, nullptr);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {extent.width, extent.height, 1};
    d.vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &region);
    VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    copied.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
    d.vkEndCommandBuffer(cmd);
    if (d.vkQueueSubmit(d.queue, 1, &submit, fence) != VK_SUCCESS)
    {
      why = "vkQueueSubmit failed";
      return;
    }
    d.vkWaitForFences(d.device, 1, &fence, VK_TRUE, UINT64_MAX);
    offscreen_image_t out;
    out.extent = list.framebuffer;
    out.device = d.name;
    out.rgba.resize(std::size_t(bytes));
    std::memcpy(out.rgba.data(), readback.mapped, out.rgba.size());
    result = std::move(out);
  }();

  if (fence)
    d.vkDestroyFence(d.device, fence, nullptr);
  if (pool)
    d.vkDestroyCommandPool(d.device, pool, nullptr);
  release(d, staging);
  release(d, readback);
  if (framebuffer)
    d.vkDestroyFramebuffer(d.device, framebuffer, nullptr);
  if (view)
    d.vkDestroyImageView(d.device, view, nullptr);
  if (image)
    d.vkDestroyImage(d.device, image, nullptr);
  if (image_memory)
    d.vkFreeMemory(d.device, image_memory, nullptr);
  return result;
}
} // namespace vui::ui::detail

namespace vui::ui
{
namespace
{
// Whether sampling `format` gives linear light: an sRGB format, which the sampler decodes, or a
// float one, which is taken to hold it. Any other holds what a screen is sent.
bool samples_linear(VkFormat format) noexcept
{
  switch (format)
  {
  case VK_FORMAT_R8_SRGB:
  case VK_FORMAT_R8G8_SRGB:
  case VK_FORMAT_R8G8B8_SRGB:
  case VK_FORMAT_B8G8R8_SRGB:
  case VK_FORMAT_R8G8B8A8_SRGB:
  case VK_FORMAT_B8G8R8A8_SRGB:
  case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
  case VK_FORMAT_BC1_RGB_SRGB_BLOCK:
  case VK_FORMAT_BC1_RGBA_SRGB_BLOCK:
  case VK_FORMAT_BC2_SRGB_BLOCK:
  case VK_FORMAT_BC3_SRGB_BLOCK:
  case VK_FORMAT_BC7_SRGB_BLOCK:
  case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
  case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
  case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
  case VK_FORMAT_ASTC_4x4_SRGB_BLOCK:
  case VK_FORMAT_ASTC_8x8_SRGB_BLOCK:
  case VK_FORMAT_R16_SFLOAT:
  case VK_FORMAT_R16G16_SFLOAT:
  case VK_FORMAT_R16G16B16_SFLOAT:
  case VK_FORMAT_R16G16B16A16_SFLOAT:
  case VK_FORMAT_R32_SFLOAT:
  case VK_FORMAT_R32G32_SFLOAT:
  case VK_FORMAT_R32G32B32_SFLOAT:
  case VK_FORMAT_R32G32B32A32_SFLOAT:
  case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
  case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
  case VK_FORMAT_BC6H_UFLOAT_BLOCK:
  case VK_FORMAT_BC6H_SFLOAT_BLOCK: return true;
  default: return false;
  }
}
} // namespace

native_texture_t vulkan_texture(std::uint64_t image_view, std::uint32_t format)
{
  native_texture_t out;
  if (!image_view)
    return out;
  out.api = render_api_t::vulkan;
  out.handle = reinterpret_cast<void *>(std::uintptr_t(image_view));
  out.encoded = !samples_linear(VkFormat(format));
  return out;
}
} // namespace vui::ui
