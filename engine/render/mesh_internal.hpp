#pragma once
#include "render/mesh.hpp"
#include <vector>

namespace ngen::render {
struct MeshNativeDraw {
    std::array<VkImageView, 5> maps{};
    VkBuffer vertices{}, indices{};
};
struct MeshRecording {
    VkCommandBuffer commands{};
    std::size_t slot{};
    VkBuffer uniform{}, vertices{}, indices{};
    VkExtent2D extent{};
    VkImageView shadow{}, irradiance{}, prefiltered{}, brdf{};
    std::span<const MeshDraw> draws;
    std::span<const MeshNativeDraw> bindings;
    bool shadow_pass{false};
    bool nebula{};
};
class MeshPipeline {
  public:
    static constexpr std::size_t draw_limit = 256;
    MeshPipeline(VkDevice device, VkPhysicalDevice physical, bool motion = false);
    ~MeshPipeline();
    MeshPipeline(const MeshPipeline &) = delete;
    MeshPipeline &operator=(const MeshPipeline &) = delete;
    [[nodiscard]] VkDeviceSize uniform_bytes() const { return scratch_.size(); }
    [[nodiscard]] std::span<const std::byte> prepare(const MeshPass &pass, VkExtent2D extent);
    // Update each slot's sets once, before either pass binds them.
    void descriptors(const MeshRecording &recording);
    void prepare_nebula();
    void record(const MeshRecording &recording);
    void close() noexcept;

  private:
    void compile(bool sky);
    VkSampler sampler(const MeshSampler &description);
    VkDevice device_{};
    std::array<VkDescriptorSetLayout, 2> descriptor_layouts_{};
    VkPipelineLayout layout_{};
    VkDescriptorPool pool_{};
    std::array<VkDescriptorSet, 2 * draw_limit * 2> sets_{};
    std::array<VkPipeline, 9> pipelines_{};
    VkPipeline nebula_{};
    VkSampler shadow_sampler_{}, environment_sampler_{};
    struct SamplerEntry {
        MeshSampler description;
        VkSampler native{};
    };
    std::array<SamplerEntry, 64> samplers_{};
    std::size_t sampler_count_{};
    VkDeviceSize frame_stride_{}, light_offset_{}, material_offset_{}, material_stride_{};
    VkDeviceSize instance_offset_{}, instance_stride_{};
    VkDeviceSize motion_offset_{}, motion_stride_{};
    std::vector<std::byte> scratch_;
};
} // namespace ngen::render
