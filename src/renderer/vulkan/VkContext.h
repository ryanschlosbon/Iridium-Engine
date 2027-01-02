#pragma once

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan.h>
#include "VulkanQueueSelection.h"
#include <vector>
#include <optional>
#include <string>


// A helper struct
// Vulkan queues (Graphics, Compute, Present) are grouped into "Families".
// We need to find which family supports what.
struct QueueFamilyIndices {
	// std::optional means "this might contain a number, or it might be empty".
	// Useful because 0 is a valid index, so we can't use "0" to mean "not found".
	std::optional<uint32_t> graphicsFamily;
	std::optional<uint32_t> presentFamily;

	// We are only "complete" if we found both a graphics queue and a presentation queue.
	bool isComplete() {
		return graphicsFamily.has_value() && presentFamily.has_value();
	}
};

struct SwapChainSupportDetails {
	VkSurfaceCapabilitiesKHR capabilities;		// Min/max resolution, image coutns, etc.
	std::vector<VkSurfaceFormatKHR> formats;	// Pixel formats, color spaces, etc.
	std::vector<VkPresentModeKHR> presentModes;	// Sync modes (e.g., vsync)
};

class VkContext {
public:
	// The Constructor takes the Window pointer so we can create the Surface
	// enableDiagnosticCheckpoints (M7.10.D, --gpu-crash-checkpoints) enables
	// VK_NV_device_diagnostic_checkpoints when the device has it.
	// VK_EXT_device_fault is enabled whenever the device supports it.
	VkContext(bool enableValidation, bool enableDebugUtils,
		bool enablePipelineStatistics, GLFWwindow* window,
		bool enableSynchronizationValidation = false,
		bool enableDiagnosticCheckpoints = false,
		bool allowMeshShaders = true);
	~VkContext();

	// Getters: The rest of the engine will need these handles later.
	VkDevice getDevice() const { return device; };
	VkPhysicalDevice getPhysicalDevice() const { return physicalDevice;  }
	VkSurfaceKHR getSurface() const { return surface; }
	VkQueue getGraphicsQueue() const { return graphicsQueue; }
	VkQueue getPresentQueue() const { return presentQueue; }
	SwapChainSupportDetails querySwapChainSupport(VkPhysicalDevice device);
	VkInstance getInstance() const { return instance; }
	uint32_t getGraphicsQueueFamily() const { return graphicsQueueFamilyIndex; }
	// M7R R4d: the upload queue (selectVulkanTransferQueueFamily). When the
	// device has neither a dedicated transfer nor a graphics-free compute
	// family it is the graphics queue itself.
	VkQueue getTransferQueue() const { return transferQueue; }
	uint32_t getTransferQueueFamily() const { return transferQueueChoice.family; }
	Iridium::VulkanTransferQueueKind getTransferQueueKind() const { return transferQueueChoice.kind; }
	double getTimestampPeriodNanoseconds() const { return timestampPeriodNanoseconds; }
	uint32_t getTimestampValidBits() const { return timestampValidBits; }
	bool hasMemoryBudget() const { return memoryBudgetEnabled; }
	bool hasDebugUtils() const { return debugUtilsEnabled; }
	bool hasPipelineStatistics() const { return pipelineStatisticsEnabled; }
	bool hasSwapchainColorspace() const { return swapchainColorspaceEnabled; }
	bool hasHdrMetadata() const { return hdrMetadataEnabled; }
	bool hasDescriptorIndexing() const { return descriptorIndexingEnabled; }
	bool hasMultiDrawIndirect() const { return multiDrawIndirectEnabled; }
	bool hasDrawIndirectFirstInstance() const {
		return drawIndirectFirstInstanceEnabled;
	}
	bool hasDrawIndirectCount() const { return drawIndirectCountEnabled; }
	// Vulkan 1.3 synchronization2 (vkCmdPipelineBarrier2); M7R R3 enables it.
	bool hasSynchronization2() const { return synchronization2Enabled; }
	// Vulkan 1.3 dynamic rendering (vkCmdBeginRendering); M7R R4a enables it.
	bool hasDynamicRendering() const { return dynamicRenderingEnabled; }
	// Vulkan 1.2 timeline semaphores; M7R R4d enables them when supported.
	bool hasTimelineSemaphore() const { return timelineSemaphoreEnabled; }
	// M7.11a: buffer device addresses (core in Vulkan 1.2).
	bool hasBufferDeviceAddress() const { return bufferDeviceAddressEnabled; }
	// M7.11d: VK_KHR_fragment_shader_barycentric (per-vertex fragment inputs).
	bool hasFragmentShaderBarycentric() const { return fragmentShaderBarycentricEnabled; }
	bool hasShaderClipDistance() const { return shaderClipDistanceEnabled; }
	// M8.3: VK_EXT_mesh_shader with the mesh stage enabled.
	bool hasMeshShader() const { return meshShaderEnabled; }
	// M8.6: shaderInt64 and shaderBufferInt64Atomics.
	bool hasInt64Atomics() const { return int64AtomicsEnabled; }
	// Storage-buffer writes from the fragment stage (fragmentStoresAndAtomics).
	bool hasFragmentStores() const { return fragmentStoresEnabled; }
	uint32_t maxMeshWorkGroupCount() const { return maxMeshWorkGroupCount_; }
	uint32_t maxMeshWorkGroupTotalCount() const { return maxMeshWorkGroupTotalCount_; }
	// M7.10.D GPU crash diagnostics (VulkanDeviceLossDiagnostics).
	bool hasDeviceFault() const { return deviceFaultEnabled; }
	bool hasDeviceFaultVendorBinary() const { return deviceFaultVendorBinaryEnabled; }
	bool hasDiagnosticCheckpoints() const { return diagnosticCheckpointsEnabled; }
	uint32_t getMaxDrawIndirectCount() const { return maxDrawIndirectCount; }
	uint32_t getMaxIndexedTextureViews() const { return maxIndexedTextureViews; }
	uint32_t getMaxIndexedSamplers() const { return maxIndexedSamplers; }
	uint32_t getMaxUpdateAfterBindDescriptors() const {
		return maxUpdateAfterBindDescriptors;
	}
	uint32_t getLoaderApiVersion() const { return loaderApiVersion; }
	const VkPhysicalDeviceProperties& getPhysicalDeviceProperties() const {
		return physicalDeviceProperties;
	}
	const VkPhysicalDeviceIDProperties& getPhysicalDeviceIdProperties() const {
		return physicalDeviceIdProperties;
	}
	const VkPhysicalDeviceDriverProperties& getPhysicalDeviceDriverProperties() const {
		return physicalDeviceDriverProperties;
	}
	const std::vector<std::string>& getActiveTools() const { return activeTools; }

	bool enableValidationLayers;
private:
	bool requestDebugUtils = false;
	bool debugUtilsEnabled = false;
	// The Connection to the Driver
	VkInstance instance;
	VkDebugUtilsMessengerEXT debugMessenger;

	// The Connection to the Window
	VkSurfaceKHR surface;

	// The Physical Hardware (GPU)
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;

	// The Logical Interface (The "Virtual" GPU we send commands to)
	VkDevice device;

	// The Command Ports
	VkQueue graphicsQueue;
	VkQueue presentQueue;
	VkQueue transferQueue = VK_NULL_HANDLE;
	Iridium::VulkanTransferQueueChoice transferQueueChoice{};

	uint32_t graphicsQueueFamilyIndex;
	double timestampPeriodNanoseconds = 0.0;
	uint32_t timestampValidBits = 0;
	bool memoryBudgetEnabled = false;
	bool pipelineStatisticsRequested = false;
	bool pipelineStatisticsEnabled = false;
	bool swapchainColorspaceEnabled = false;
	bool hdrMetadataEnabled = false;
	bool descriptorIndexingEnabled = false;
	bool multiDrawIndirectEnabled = false;
	bool drawIndirectFirstInstanceEnabled = false;
	bool drawIndirectCountEnabled = false;
	bool synchronization2Enabled = false;
	bool dynamicRenderingEnabled = false;
	bool timelineSemaphoreEnabled = false;
	bool bufferDeviceAddressEnabled = false;
	bool fragmentShaderBarycentricEnabled = false;
	bool shaderClipDistanceEnabled = false;
	bool meshShaderEnabled = false;
	// M8b.6: false (--mesh-shaders off) never enables the extension.
	bool meshShadersAllowed = true;
	bool int64AtomicsEnabled = false;
	bool fragmentStoresEnabled = false;
	uint32_t maxMeshWorkGroupCount_ = 0;
	uint32_t maxMeshWorkGroupTotalCount_ = 0;
	bool synchronizationValidationRequested = false;
	bool diagnosticCheckpointsRequested = false;
	bool diagnosticCheckpointsEnabled = false;
	bool deviceFaultEnabled = false;
	bool deviceFaultVendorBinaryEnabled = false;
	uint32_t maxDrawIndirectCount = 0;
	uint32_t maxIndexedTextureViews = 0;
	uint32_t maxIndexedSamplers = 0;
	uint32_t maxUpdateAfterBindDescriptors = 0;
	uint32_t loaderApiVersion = VK_API_VERSION_1_0;
	VkPhysicalDeviceProperties physicalDeviceProperties{};
	VkPhysicalDeviceIDProperties physicalDeviceIdProperties{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
	VkPhysicalDeviceDriverProperties physicalDeviceDriverProperties{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
	std::vector<std::string> activeTools;

	// Internal Setup Functions
	// These break the massive intialization process into small steps.
	void createInstance();
	void setupDebugMessenger();
	void createSurface(GLFWwindow* window);
	void pickPhysicalDevice();
	void createLogicalDevice();
	// Helpers
	bool isDeviceSuitable(VkPhysicalDevice device);
	QueueFamilyIndices findQueueFamilies(VkPhysicalDevice device);
	bool checkDeviceExtensionSupport(VkPhysicalDevice device);
};
