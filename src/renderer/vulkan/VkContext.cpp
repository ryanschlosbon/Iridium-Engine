#include "VkContext.h"
#include <iostream>
#include <set>
#include <stdexcept>
#include <cstring>
#include <algorithm>

// The list of validation layers we want (The Police)
// These catch errors. We have to call it manually
const std::vector<const char*> validationLayers = {
	"VK_LAYER_KHRONOS_validation"
};

// The list of features we need from the GPU
// "VK_KHR_swapchain" allows the GPU to send images to the Windows/Linux window system.
const std::vector<const char*> deviceExtensions = {
	VK_KHR_SWAPCHAIN_EXTENSION_NAME
};

// Proxy Function 1: Create the Messenger 
VkResult CreateDebugUtilsMessengerEXT(VkInstance instance, const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo, 
	const VkAllocationCallbacks* pAllocator, VkDebugUtilsMessengerEXT* pDebugMessenger) {
	// Lookup the function address
	auto func = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, 
		"vkCreateDebugUtilsMessengerEXT");

	// If found, call it. If not, return an error.
	if (func != nullptr) {
		return func(instance, pCreateInfo, pAllocator, pDebugMessenger);
	}
	else {
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	}
}

// Proxy Function 2: Destroy the Messenger
void DestroyDebugUtilsMessengerEXT(VkInstance instance, VkDebugUtilsMessengerEXT debugMessenger, 
	const VkAllocationCallbacks* pAllocator) {
	auto func = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, 
		"vkDestroyDebugUtilsMessengerEXT");
	if (func != nullptr) {
		func(instance, debugMessenger, pAllocator);
	}
}

// The Callback Function
// The function that gets called when Vulkan finds an error.
// The message is formatted and then printed to std::cerr.
static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
	VkDebugUtilsMessageTypeFlagsEXT messageType,
	const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
	void* pUserData) {
	std::cerr << "[Validation]: " << pCallbackData->pMessage << std::endl;

	// Return VK_FALSE to tell Vulkan "Don't abort the call, let it continue"
	// (unless it's fatal, but usually we want to keep going to see more errors)
	return VK_FALSE;
}

// Constructor
VkContext::VkContext(bool enableValidation, bool enableDebugUtils,
	bool enablePipelineStatistics, GLFWwindow* window,
	bool enableSynchronizationValidation, bool enableDiagnosticCheckpoints,
	bool allowMeshShaders)
	: enableValidationLayers(enableValidation),
	  synchronizationValidationRequested(
		  enableValidation && enableSynchronizationValidation),
	  diagnosticCheckpointsRequested(enableDiagnosticCheckpoints),
	  requestDebugUtils(enableValidation || enableDebugUtils),
	  pipelineStatisticsRequested(enablePipelineStatistics) {
	meshShadersAllowed = allowMeshShaders;   // M8b.6
	// Initialize the library
	createInstance();

	// Start the police if enabled
	setupDebugMessenger();

	// Connect to a window
	createSurface(window);

	// Find the GPU
	pickPhysicalDevice();

	// Turn on the GPU features
	createLogicalDevice();

}

// Destructor
VkContext::~VkContext() {
	// Cleanup happens in reverse order of creation
	// Shutdown the Logical Device
	vkDestroyDevice(device, nullptr);

	// Shutdown the Debug Messenger
	if (enableValidationLayers) {
		DestroyDebugUtilsMessengerEXT(instance, debugMessenger, nullptr);
	}

	// Destroy the Window Surface
	vkDestroySurfaceKHR(instance, surface, nullptr);

	// Finally, shutdown the Instance
	vkDestroyInstance(instance, nullptr);
}

void VkContext::createInstance() {
	auto enumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
		vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
	if (enumerateInstanceVersion != nullptr) {
		(void)enumerateInstanceVersion(&loaderApiVersion);
	}
	// App Info
	// Optional, but allows GPU drivers to look at this name. This allows them to load optimized driver profiles
	// For now it will load the default profile
	VkApplicationInfo appInfo{};
	appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	appInfo.pApplicationName = "Iridium Engine";
	appInfo.apiVersion = VK_API_VERSION_1_3;

	// Create Info (Global Settings)
	VkInstanceCreateInfo createInfo{};
	createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	createInfo.pApplicationInfo = &appInfo;

	// Extensions
	// Ask GLFW: "What extensions do I need to talk to this OS window?"
	uint32_t glfwExtensionCount = 0;
	const char** glfwExtensions;
	glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);

	// Convert to a vector so we can add more later as needed
	std::vector<const char*> extensions(glfwExtensions, glfwExtensions + glfwExtensionCount);

	// 1. MAC SPECIFIC: Enable Portability Enumeration Extension
	// This flags to the loader that we want to see MoltenVK devices.
	#ifdef __APPLE__
		extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
		// You might also need this one for proper device properties on Mac
		extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
	#endif

	uint32_t availableExtensionCount = 0;
	vkEnumerateInstanceExtensionProperties(nullptr, &availableExtensionCount, nullptr);
	std::vector<VkExtensionProperties> availableExtensions(availableExtensionCount);
	vkEnumerateInstanceExtensionProperties(nullptr, &availableExtensionCount,
		availableExtensions.data());
	debugUtilsEnabled = requestDebugUtils && std::any_of(availableExtensions.begin(),
		availableExtensions.end(), [](const VkExtensionProperties& extension) {
			return strcmp(extension.extensionName,
				VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
		});
	swapchainColorspaceEnabled = std::any_of(availableExtensions.begin(),
		availableExtensions.end(), [](const VkExtensionProperties& extension) {
			return strcmp(extension.extensionName,
				VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0;
		});
	if (enableValidationLayers && !debugUtilsEnabled) {
		throw std::runtime_error("Vulkan validation requires VK_EXT_debug_utils");
	}

	// Validation messages and GPU profiler annotations share Debug Utils.
	if (debugUtilsEnabled) {
		extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
	}
	if (swapchainColorspaceEnabled) {
		extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
	}
	createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
	createInfo.ppEnabledExtensionNames = extensions.data();

	// Layers
	// Synchronization validation (M7R R3) is an explicit layer feature: it is
	// expensive and only requested with --validation-sync.
	const VkValidationFeatureEnableEXT synchronizationValidation =
		VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
	VkValidationFeaturesEXT validationFeatures{
		VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT };
	validationFeatures.enabledValidationFeatureCount = 1;
	validationFeatures.pEnabledValidationFeatures = &synchronizationValidation;
	if (enableValidationLayers) {
		createInfo.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
		createInfo.ppEnabledLayerNames = validationLayers.data();
		if (synchronizationValidationRequested) {
			createInfo.pNext = &validationFeatures;
		}
	}
	else {
		createInfo.enabledLayerCount = 0;
	}

	// 2. MAC SPECIFIC: Set the Flag
	#ifdef __APPLE__
		createInfo.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
	#endif

	// User Vulkan Check
	// If it fails it means the user doesn't have Vulkan installed, or something is wrong with the installation
	if (vkCreateInstance(&createInfo, nullptr, &instance) != VK_SUCCESS) {
		throw std::runtime_error("failed to create instance!");
	}
}

void VkContext::setupDebugMessenger() {
	if (!enableValidationLayers) return;

	VkDebugUtilsMessengerCreateInfoEXT createInfo{};
	createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;

	// Severity: warning | Error (we usually ignore "info" and "verbose" to avoid spam
	createInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | 
		VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	//Type: general | validation | performance
	createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | 
		VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	createInfo.pfnUserCallback = debugCallback;

	if (CreateDebugUtilsMessengerEXT(instance, &createInfo, nullptr, &debugMessenger) != VK_SUCCESS) {
		throw std::runtime_error("failed to set up debug messenger!");
	}
}

void VkContext::createSurface(GLFWwindow* window) {
	// GLFW handles the platform-specific ugliness (Win32 HWND / Linux XCB) for us.
	if (glfwCreateWindowSurface(instance, window, nullptr, &surface) != VK_SUCCESS) {
		throw std::runtime_error("failed to create window surface!");
	}
}

void VkContext::pickPhysicalDevice() {
	// Count the GPUs
	uint32_t deviceCount = 0;
	vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);

	if (deviceCount == 0) {
		throw std::runtime_error("failed to find GPUs with Vulkan support!");
	}

	// Get the list of GPUs
	std::vector<VkPhysicalDevice> devices(deviceCount);
	vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data());

	// interview each one
	for (const auto& device : devices) {
		if (isDeviceSuitable(device)) {
			physicalDevice = device;
			break; // We found one, stop looking
		}
	}

	if (physicalDevice == VK_NULL_HANDLE) {
		throw std::runtime_error("failed to find a suitable GPU");
	}

	physicalDeviceIdProperties.pNext = &physicalDeviceDriverProperties;
	VkPhysicalDeviceProperties2 properties2{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
	properties2.pNext = &physicalDeviceIdProperties;
	vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
	physicalDeviceProperties = properties2.properties;
	timestampPeriodNanoseconds = physicalDeviceProperties.limits.timestampPeriod;

	uint32_t toolCount = 0;
	if (vkGetPhysicalDeviceToolProperties(physicalDevice, &toolCount, nullptr) ==
		VK_SUCCESS && toolCount != 0) {
		std::vector<VkPhysicalDeviceToolProperties> tools(toolCount);
		for (auto& tool : tools) {
			tool.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TOOL_PROPERTIES;
		}
		if (vkGetPhysicalDeviceToolProperties(physicalDevice, &toolCount,
			tools.data()) == VK_SUCCESS) {
			activeTools.reserve(toolCount);
			for (uint32_t index = 0; index < toolCount; ++index) {
				std::string description = tools[index].name;
				if (tools[index].version[0] != '\0') {
					description += " ";
					description += tools[index].version;
				}
				activeTools.push_back(std::move(description));
			}
		}
	}
	uint32_t queueFamilyCount = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);
	std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
	vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount,
		queueFamilies.data());
	if (graphicsQueueFamilyIndex < queueFamilies.size()) {
		timestampValidBits = queueFamilies[graphicsQueueFamilyIndex].timestampValidBits;
	}

	std::cout << "Physical Device Selected" << std::endl;
}

// Interview Logic
bool VkContext::isDeviceSuitable(VkPhysicalDevice device) {
	// Does it have the right Queues?
	QueueFamilyIndices indices = findQueueFamilies(device);

	// Does it have the right Extensions (swapchain)?
	bool extensionsSupported = checkDeviceExtensionSupport(device);

	bool swapChainAdequate = false;
	if (extensionsSupported) {
		// Only query swapchain support if extensions are supported
		SwapChainSupportDetails swapChainSupport = querySwapChainSupport(device);

		// We need at least one format and one present mode
		swapChainAdequate = !swapChainSupport.formats.empty() && !swapChainSupport.presentModes.empty();
	}

	VkPhysicalDeviceFeatures features{};
	vkGetPhysicalDeviceFeatures(device, &features);
	return indices.isComplete() && extensionsSupported && swapChainAdequate &&
		features.samplerAnisotropy == VK_TRUE &&
		features.fillModeNonSolid == VK_TRUE &&
		features.independentBlend == VK_TRUE &&
		// M9.8e: transparency writes reactive coverage as a second blend source.
		features.dualSrcBlend == VK_TRUE &&
		features.imageCubeArray == VK_TRUE;
}

// Extension checker
bool VkContext::checkDeviceExtensionSupport(VkPhysicalDevice device) {
	// Get all extensions this specific GPU supports
	uint32_t extensionCount;
	vkEnumerateDeviceExtensionProperties(device, nullptr, &extensionCount, nullptr);

	std::vector<VkExtensionProperties> availableExtensions(extensionCount);
	vkEnumerateDeviceExtensionProperties(device, nullptr, &extensionCount, availableExtensions.data());

	// Create a set of extensions we NEED (from our constant list at the top)
	std::set<std::string> requiredExtensions(deviceExtensions.begin(), deviceExtensions.end());

	// Loop through available ones and "check off" the ones we need
	for (const auto& extension : availableExtensions) {
		requiredExtensions.erase(extension.extensionName);
	}
	
	// If the required set is empty, ity means we found everything we needed.
	return requiredExtensions.empty();
}

QueueFamilyIndices VkContext::findQueueFamilies(VkPhysicalDevice device) {
	QueueFamilyIndices indices;

	// Get the properties
	uint32_t queueFamilyCount = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, nullptr);

	std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
	vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, queueFamilies.data());

	// iterate through them to find the ones we need
	int i = 0;
	for (const auto& queueFamily : queueFamilies) {
		// A. Does this family support Graphics?
		// We check the bitmask
		if (queueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			indices.graphicsFamily = i;
			this->graphicsQueueFamilyIndex = i;
		}

		// B. Does this family support presenting to the window?
		VkBool32 presentSupport = false;
		vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &presentSupport);
		if (presentSupport) {
			indices.presentFamily = i;
		}

		// C. Early Exit
		// If we found both, we can stop looking.
		if (indices.isComplete()) {
			break;
		}

		i++;
	}

	return indices;
}

void VkContext::createLogicalDevice() {
    // 1. Queue Family Logic
    QueueFamilyIndices indices = findQueueFamilies(physicalDevice);

    // M7R R4d: the upload queue family (dedicated transfer, else graphics-free
    // compute, else graphics).
    {
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount,
            families.data());
        transferQueueChoice = Iridium::selectVulkanTransferQueueFamily(families,
            indices.graphicsFamily.value());
    }

    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
    std::set<uint32_t> uniqueQueueFamilies = {
       indices.graphicsFamily.value(),
       indices.presentFamily.value(),
       transferQueueChoice.family
    };

    float queuePriority = 1.0f;

    for (uint32_t queueFamily : uniqueQueueFamilies) {
       VkDeviceQueueCreateInfo queueCreateInfo{};
       queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
       queueCreateInfo.queueFamilyIndex = queueFamily;
       queueCreateInfo.queueCount = 1;
       queueCreateInfo.pQueuePriorities = &queuePriority;
       queueCreateInfos.push_back(queueCreateInfo);
    }

    // 2. Device Features
    VkPhysicalDeviceFeatures deviceFeatures{};
    deviceFeatures.samplerAnisotropy = VK_TRUE;
	deviceFeatures.fillModeNonSolid = VK_TRUE;
	deviceFeatures.independentBlend = VK_TRUE;
	deviceFeatures.dualSrcBlend = VK_TRUE;
    deviceFeatures.imageCubeArray = VK_TRUE;
    VkPhysicalDeviceFeatures supportedFeatures{};
	vkGetPhysicalDeviceFeatures(physicalDevice, &supportedFeatures);
	pipelineStatisticsEnabled = pipelineStatisticsRequested &&
		supportedFeatures.pipelineStatisticsQuery == VK_TRUE;
	deviceFeatures.pipelineStatisticsQuery = pipelineStatisticsEnabled
		? VK_TRUE : VK_FALSE;
	multiDrawIndirectEnabled = supportedFeatures.multiDrawIndirect == VK_TRUE;
	// M7.8.2: virtual shadow pages are placed in their pool tile and clipped to it
	// with four clip distances (ADR-0022 section 5).
	shaderClipDistanceEnabled = supportedFeatures.shaderClipDistance == VK_TRUE;
	deviceFeatures.shaderClipDistance = shaderClipDistanceEnabled ? VK_TRUE : VK_FALSE;
	drawIndirectFirstInstanceEnabled =
		supportedFeatures.drawIndirectFirstInstance == VK_TRUE;
	deviceFeatures.multiDrawIndirect = multiDrawIndirectEnabled
		? VK_TRUE : VK_FALSE;
	deviceFeatures.drawIndirectFirstInstance =
		drawIndirectFirstInstanceEnabled ? VK_TRUE : VK_FALSE;
	maxDrawIndirectCount = physicalDeviceProperties.limits.maxDrawIndirectCount;

    VkPhysicalDeviceVulkan13Features supportedVulkan13{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features supportedVulkan12{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    supportedVulkan12.pNext = &supportedVulkan13;
    VkPhysicalDeviceFeatures2 supportedFeatures2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
    supportedFeatures2.pNext = &supportedVulkan12;
    vkGetPhysicalDeviceFeatures2(physicalDevice, &supportedFeatures2);

    descriptorIndexingEnabled =
        supportedVulkan12.runtimeDescriptorArray == VK_TRUE &&
        supportedVulkan12.descriptorBindingPartiallyBound == VK_TRUE &&
        supportedVulkan12.descriptorBindingSampledImageUpdateAfterBind == VK_TRUE &&
        supportedVulkan12.descriptorBindingVariableDescriptorCount == VK_TRUE &&
        supportedVulkan12.shaderSampledImageArrayNonUniformIndexing == VK_TRUE;
	drawIndirectCountEnabled = supportedVulkan12.drawIndirectCount == VK_TRUE;
	// M8.6 (ADR-0019): 64-bit atomics on a storage buffer, for the software
	// cluster rasterizer's per-pixel depth-and-name buffer.
	int64AtomicsEnabled = supportedFeatures.shaderInt64 == VK_TRUE &&
		supportedVulkan12.shaderBufferInt64Atomics == VK_TRUE;
	deviceFeatures.shaderInt64 = int64AtomicsEnabled ? VK_TRUE : VK_FALSE;
	// M8 gate 4: the software raster merge empties the buffer it reads.
	fragmentStoresEnabled = supportedFeatures.fragmentStoresAndAtomics == VK_TRUE;
	deviceFeatures.fragmentStoresAndAtomics = fragmentStoresEnabled ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceVulkan12Features enabledVulkan12{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    enabledVulkan12.shaderBufferInt64Atomics = int64AtomicsEnabled ? VK_TRUE : VK_FALSE;
    if (descriptorIndexingEnabled) {
        enabledVulkan12.runtimeDescriptorArray = VK_TRUE;
        enabledVulkan12.descriptorBindingPartiallyBound = VK_TRUE;
        enabledVulkan12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        enabledVulkan12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        enabledVulkan12.descriptorBindingVariableDescriptorCount = VK_TRUE;

        VkPhysicalDeviceDescriptorIndexingProperties indexingProperties{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES };
        VkPhysicalDeviceProperties2 properties2{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
        properties2.pNext = &indexingProperties;
        vkGetPhysicalDeviceProperties2(physicalDevice, &properties2);
        maxIndexedTextureViews =
            indexingProperties.maxDescriptorSetUpdateAfterBindSampledImages;
        maxIndexedSamplers =
            indexingProperties.maxDescriptorSetUpdateAfterBindSamplers;
        maxUpdateAfterBindDescriptors =
            indexingProperties.maxUpdateAfterBindDescriptorsInAllPools;
    }
	if (drawIndirectCountEnabled)
		enabledVulkan12.drawIndirectCount = VK_TRUE;
	// M7R R4d: timeline semaphores (core in Vulkan 1.2) for the upload and
	// graphics timelines; without them uploads stay legacy-blocking and frames
	// keep their fences.
	timelineSemaphoreEnabled = supportedVulkan12.timelineSemaphore == VK_TRUE;
	if (timelineSemaphoreEnabled)
		enabledVulkan12.timelineSemaphore = VK_TRUE;
	// M7.11a: buffer device addresses (core in Vulkan 1.2) let the visibility
	// resolve read geometry arenas directly; nothing else depends on them.
	bufferDeviceAddressEnabled = supportedVulkan12.bufferDeviceAddress == VK_TRUE;
	if (bufferDeviceAddressEnabled)
		enabledVulkan12.bufferDeviceAddress = VK_TRUE;
	// M7R R3: synchronization2 is enabled when available (core in Vulkan 1.3);
	// barrier recording migrates to vkCmdPipelineBarrier2 incrementally.
	synchronization2Enabled = supportedVulkan13.synchronization2 == VK_TRUE;
	// M7R R4a: dynamic rendering (core in Vulkan 1.3) is enabled when
	// available; passes migrate from render passes one at a time.
	dynamicRenderingEnabled = supportedVulkan13.dynamicRendering == VK_TRUE;
	VkPhysicalDeviceVulkan13Features enabledVulkan13{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
	enabledVulkan13.synchronization2 = synchronization2Enabled ? VK_TRUE : VK_FALSE;
	enabledVulkan13.dynamicRendering = dynamicRenderingEnabled ? VK_TRUE : VK_FALSE;
	const bool vulkan13FeaturesEnabled = synchronization2Enabled || dynamicRenderingEnabled;
	enabledVulkan12.pNext = vulkan13FeaturesEnabled ? &enabledVulkan13 : nullptr;

    // 3. Extensions Setup (THE MAC COMPATIBILITY FIX)
    // Start with the Swapchain extension, which is required on all platforms.
    std::vector<const char*> deviceExtensions = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME
    };

    // Check if the device supports the "Portability Subset" extension.
    // This is required for MoltenVK (macOS) but not for standard Vulkan drivers.
    uint32_t extensionCount;
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, nullptr);
    std::vector<VkExtensionProperties> availableExtensions(extensionCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extensionCount, availableExtensions.data());

    for (const auto& extension : availableExtensions) {
        if (strcmp(extension.extensionName, "VK_KHR_portability_subset") == 0) {
            deviceExtensions.push_back("VK_KHR_portability_subset");
        }
        if (strcmp(extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0) {
            deviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            memoryBudgetEnabled = true;
        }
		if (strcmp(extension.extensionName, VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0) {
			deviceExtensions.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
			hdrMetadataEnabled = true;
		}
		// M7.10.D: device-loss diagnostics. Fault reports are free until a
		// loss; checkpoints are command-buffer breadcrumbs (opt-out switch).
		if (strcmp(extension.extensionName, VK_EXT_DEVICE_FAULT_EXTENSION_NAME) == 0)
			deviceFaultEnabled = true;
		// M7.11d: per-vertex fragment inputs (the visibility raster's
		// triangle identity without gl_PrimitiveID).
		if (strcmp(extension.extensionName,
				VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME) == 0)
			fragmentShaderBarycentricEnabled = true;
		// M8.3: mesh shaders draw cluster geometry (virtualized path).
		if (meshShadersAllowed &&
				strcmp(extension.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0)
			meshShaderEnabled = true;
		if (diagnosticCheckpointsRequested && strcmp(extension.extensionName,
				VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME) == 0) {
			deviceExtensions.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
			diagnosticCheckpointsEnabled = true;
		}
    }
	VkPhysicalDeviceFaultFeaturesEXT enabledFault{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
	if (deviceFaultEnabled) {
		VkPhysicalDeviceFaultFeaturesEXT supportedFault{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
		VkPhysicalDeviceFeatures2 faultFeatures2{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		faultFeatures2.pNext = &supportedFault;
		vkGetPhysicalDeviceFeatures2(physicalDevice, &faultFeatures2);
		deviceFaultEnabled = supportedFault.deviceFault == VK_TRUE;
		deviceFaultVendorBinaryEnabled = deviceFaultEnabled &&
			supportedFault.deviceFaultVendorBinary == VK_TRUE;
		if (deviceFaultEnabled) {
			deviceExtensions.push_back(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
			enabledFault.deviceFault = VK_TRUE;
			enabledFault.deviceFaultVendorBinary =
				deviceFaultVendorBinaryEnabled ? VK_TRUE : VK_FALSE;
		}
	}

	VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR enabledBarycentric{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR };
	if (fragmentShaderBarycentricEnabled) {
		VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR supportedBarycentric{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR };
		VkPhysicalDeviceFeatures2 barycentricFeatures2{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		barycentricFeatures2.pNext = &supportedBarycentric;
		vkGetPhysicalDeviceFeatures2(physicalDevice, &barycentricFeatures2);
		fragmentShaderBarycentricEnabled =
			supportedBarycentric.fragmentShaderBarycentric == VK_TRUE;
		if (fragmentShaderBarycentricEnabled) {
			deviceExtensions.push_back(
				VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME);
			enabledBarycentric.fragmentShaderBarycentric = VK_TRUE;
		}
	}

	// M8.3: only the mesh stage is used; task shaders, multiview and
	// per-primitive shading rate stay off.
	VkPhysicalDeviceMeshShaderFeaturesEXT enabledMeshShader{
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
	if (meshShaderEnabled) {
		VkPhysicalDeviceMeshShaderFeaturesEXT supportedMeshShader{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT };
		VkPhysicalDeviceFeatures2 meshFeatures2{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		meshFeatures2.pNext = &supportedMeshShader;
		vkGetPhysicalDeviceFeatures2(physicalDevice, &meshFeatures2);
		VkPhysicalDeviceMeshShaderPropertiesEXT meshProperties{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT };
		VkPhysicalDeviceProperties2 meshProperties2{
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
		meshProperties2.pNext = &meshProperties;
		vkGetPhysicalDeviceProperties2(physicalDevice, &meshProperties2);
		// The cluster format needs 128 vertices and 128 triangles per mesh
		// shader invocation; the specification's minimum is 256 of each.
		meshShaderEnabled = supportedMeshShader.meshShader == VK_TRUE &&
			meshProperties.maxMeshOutputVertices >= 128u &&
			meshProperties.maxMeshOutputPrimitives >= 128u;
		if (meshShaderEnabled) {
			deviceExtensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
			enabledMeshShader.meshShader = VK_TRUE;
			maxMeshWorkGroupCount_ = meshProperties.maxMeshWorkGroupCount[0];
			maxMeshWorkGroupTotalCount_ = meshProperties.maxMeshWorkGroupTotalCount;
		}
	}

    // 4. Create the Logical Device
    VkDeviceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;

    createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
    createInfo.pQueueCreateInfos = queueCreateInfos.data();

    createInfo.pEnabledFeatures = &deviceFeatures;
    createInfo.pNext = descriptorIndexingEnabled || drawIndirectCountEnabled ||
		timelineSemaphoreEnabled || bufferDeviceAddressEnabled ||
		vulkan13FeaturesEnabled ? &enabledVulkan12 : nullptr;
	if (deviceFaultEnabled) {
		enabledFault.pNext = const_cast<void*>(createInfo.pNext);
		createInfo.pNext = &enabledFault;
	}
	if (fragmentShaderBarycentricEnabled) {
		enabledBarycentric.pNext = const_cast<void*>(createInfo.pNext);
		createInfo.pNext = &enabledBarycentric;
	}
	if (meshShaderEnabled) {
		enabledMeshShader.pNext = const_cast<void*>(createInfo.pNext);
		createInfo.pNext = &enabledMeshShader;
	}

    // Pass the dynamically created list of extensions
    createInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
    createInfo.ppEnabledExtensionNames = deviceExtensions.data();

    // Device layers are deprecated and ignored. Validation is enabled at the
    // instance; keeping this pair zeroed also avoids capture-layer rewrites that
    // can otherwise leave an invalid count/pointer pair at vkCreateDevice.
    createInfo.enabledLayerCount = 0;
    createInfo.ppEnabledLayerNames = nullptr;

    if (vkCreateDevice(physicalDevice, &createInfo, nullptr, &device) != VK_SUCCESS) {
       throw std::runtime_error("failed to create logical device");
    }

    // 5. Retrieve Queue Handles
    vkGetDeviceQueue(device, indices.graphicsFamily.value(), 0, &graphicsQueue);
    vkGetDeviceQueue(device, indices.presentFamily.value(), 0, &presentQueue);
    vkGetDeviceQueue(device, transferQueueChoice.family, 0, &transferQueue);
}

SwapChainSupportDetails VkContext::querySwapChainSupport(VkPhysicalDevice device) {
	SwapChainSupportDetails details;

	// Capabilities
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device, surface, &details.capabilities);

	// Formats
	uint32_t formatCount;
	vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, nullptr);

	if (formatCount != 0) {
		details.formats.resize(formatCount);
		vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formatCount, details.formats.data());
	}

	// Present Modes
	uint32_t presentModeCount;
	vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &presentModeCount, nullptr);

	if (presentModeCount != 0) {
		details.presentModes.resize(presentModeCount);
		vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &presentModeCount, details.presentModes.data());
	}

	return details;
}
