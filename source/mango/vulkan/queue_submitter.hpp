/*
    MANGO Multimedia Development Platform
    Copyright (C) 2012-2026 Twilight Finland 3D Oy Ltd. All rights reserved.
*/
#pragma once

#include <mango/core/configure.hpp>
#include <mango/core/memory.hpp>
#include <mango/vulkan/vulkan_api.hpp>
#include <mango/vulkan/texture_decoder.hpp>

namespace mango::vulkan
{

    // Every codec submit to the caller's queue goes through here: through the
    // configured QueueSubmit hook when one is set, else vkQueueSubmit.
    // submitAndWait() waits on a fence of its own (created once, on first use or by
    // createFence(), and reset per submit) rather than on the whole queue, so it is
    // used by one thread at a time.
    class QueueSubmitter : public NonCopyable
    {
    protected:
        VkDevice m_device = VK_NULL_HANDLE;
        VkQueue m_queue = VK_NULL_HANDLE;
        QueueSubmit m_hook;
        VkFence m_fence = VK_NULL_HANDLE;

    public:
        QueueSubmitter(VkDevice device, VkQueue queue, const QueueSubmit& hook)
            : m_device(device)
            , m_queue(queue)
            , m_hook(hook)
        {
        }

        ~QueueSubmitter()
        {
            if (m_fence != VK_NULL_HANDLE)
            {
                vkDestroyFence(m_device, m_fence, nullptr);
            }
        }

        // The fence submitAndWait() waits on.
        VkResult createFence()
        {
            if (m_fence != VK_NULL_HANDLE)
            {
                return VK_SUCCESS;
            }
            VkFenceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            const VkResult result = vkCreateFence(m_device, &info, nullptr, &m_fence);
            if (result != VK_SUCCESS)
            {
                m_fence = VK_NULL_HANDLE;
            }
            return result;
        }

        VkResult submit(const VkSubmitInfo& info, VkFence fence) const
        {
            if (m_hook)
            {
                return m_hook(m_queue, 1, &info, fence);
            }
            return vkQueueSubmit(m_queue, 1, &info, fence);
        }

        // Submits one command buffer and waits for it alone.
        VkResult submitAndWait(VkCommandBuffer cmd)
        {
            VkResult result = createFence();
            if (result != VK_SUCCESS)
            {
                return result;
            }

            result = vkResetFences(m_device, 1, &m_fence);
            if (result != VK_SUCCESS)
            {
                return result;
            }

            VkSubmitInfo info
            {
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                .commandBufferCount = 1,
                .pCommandBuffers = &cmd,
            };
            result = submit(info, m_fence);
            if (result != VK_SUCCESS)
            {
                return result;
            }
            return vkWaitForFences(m_device, 1, &m_fence, VK_TRUE, UINT64_MAX);
        }
    };

} // namespace mango::vulkan
