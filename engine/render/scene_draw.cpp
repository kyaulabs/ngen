#include "render/scene_draw.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ngen::render {
namespace {
constexpr std::size_t draw_limit = 256;
using Vector = std::array<double, 3>;
Vector cross(const Vector &a, const Vector &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
double dot(const Vector &a, const Vector &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
std::optional<double> normal(const std::array<float, 16> &model, shader::Matrix &output) {
    const Vector a{model[0], model[1], model[2]}, b{model[4], model[5], model[6]},
        c{model[8], model[9], model[10]};
    const auto bc = cross(b, c);
    const auto determinant = dot(a, bc);
    if (!std::isfinite(determinant) || determinant == 0)
        return {};
    const std::array columns{bc, cross(c, a), cross(a, b)};
    output = {};
    output.columns[15] = 1;
    for (std::size_t column = 0; column < 3; ++column)
        for (std::size_t row = 0; row < 3; ++row) {
            const auto value = columns[column][row] / determinant;
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                return {};
            output.columns[column * 4 + row] = static_cast<float>(value);
        }
    return determinant;
}
bool rigid(const shader::Matrix &root) {
    const auto &m = root.columns;
    if (m[3] != 0 || m[7] != 0 || m[11] != 0 || m[15] != 1 || std::abs(m[12]) > 16384 ||
        std::abs(m[13]) > 16384 || std::abs(m[14]) > 16384)
        return false;
    const Vector a{m[0], m[1], m[2]}, b{m[4], m[5], m[6]}, c{m[8], m[9], m[10]};
    constexpr double tolerance = 1e-4;
    return std::abs(dot(a, a) - 1) <= tolerance && std::abs(dot(b, b) - 1) <= tolerance &&
           std::abs(dot(c, c) - 1) <= tolerance && std::abs(dot(a, b)) <= tolerance &&
           std::abs(dot(a, c)) <= tolerance && std::abs(dot(b, c)) <= tolerance &&
           std::abs(dot(a, cross(b, c)) - 1) <= tolerance;
}
std::optional<shader::Matrix> compose_root(const shader::Matrix &root,
                                           const std::array<float, 16> &local) {
    shader::Matrix result{};
    for (std::size_t column = 0; column < 4; ++column)
        for (std::size_t row = 0; row < 4; ++row) {
            double value = 0;
            for (std::size_t k = 0; k < 4; ++k)
                value += static_cast<double>(root.columns[k * 4 + row]) * local[column * 4 + k];
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                return {};
            result.columns[column * 4 + row] = static_cast<float>(value);
        }
    return result;
}
MeshSampler sampler(const assets::Sampler *source) {
    MeshSampler output{};
    if (!source)
        return output;
    output.mag = source->mag == 9728 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    switch (source->min) {
    case 9728:
        output.min = VK_FILTER_NEAREST;
        output.mipmaps = false;
        break;
    case 9729:
        output.min = VK_FILTER_LINEAR;
        output.mipmaps = false;
        break;
    case 9984:
        output.min = VK_FILTER_NEAREST;
        output.mip = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        break;
    case 9985:
        output.min = VK_FILTER_LINEAR;
        output.mip = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        break;
    case 9986:
        output.min = VK_FILTER_NEAREST;
        output.mip = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        break;
    default:
        break;
    }
    const auto address = [](std::uint32_t value) {
        return value == 33071 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                              : (value == 33648 ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                                : VK_SAMPLER_ADDRESS_MODE_REPEAT);
    };
    output.u = address(source->s);
    output.v = address(source->t);
    return output;
}
// Fixed forward tier: retain all CPU definitions, choose the 16 point-light
// instances with greatest estimated irradiance at the admitted scene center.
std::variant<shader::LightConstants, Failure> lights(const assets::Scene &scene,
                                                     const shader::Matrix &root) {
    struct Selection {
        double score{-1};
        std::uint32_t instance{};
    };
    std::array<Selection, shader::local_light_capacity> selected{};
    Vector center{};
    double radius2 = 0;
    for (std::size_t i = 0; i < 3; ++i) {
        center[i] = (static_cast<double>(scene.bounds.minimum[i]) + scene.bounds.maximum[i]) * .5;
        const auto half =
            (static_cast<double>(scene.bounds.maximum[i]) - scene.bounds.minimum[i]) * .5;
        radius2 += half * half;
    }
    for (std::size_t i = 0; i < scene.light_instances.size(); ++i) {
        const auto &instance = scene.light_instances[i];
        const auto &light = scene.lights[instance.light];
        Vector delta{};
        for (std::size_t axis = 0; axis < 3; ++axis)
            delta[axis] = instance.transform[12 + axis] - center[axis];
        const auto distance2 = dot(delta, delta);
        if (light.range > 0 &&
            std::sqrt(distance2) > static_cast<double>(light.range) + std::sqrt(radius2))
            continue;
        const auto score = static_cast<double>(light.intensity) / std::max(1.0, distance2);
        if (score <= 0)
            continue;
        for (std::size_t slot = 0; slot < selected.size(); ++slot)
            if (score > selected[slot].score) {
                for (std::size_t tail = selected.size() - 1; tail > slot; --tail)
                    selected[tail] = selected[tail - 1];
                selected[slot] = {score, static_cast<std::uint32_t>(i)};
                break;
            }
    }
    shader::LightConstants output{};
    for (const auto &choice : selected) {
        if (choice.score < 0)
            break;
        const auto &instance = scene.light_instances[choice.instance];
        const auto &light = scene.lights[instance.light];
        const auto transform = compose_root(root, instance.transform);
        if (!transform)
            return Failure{"rooted scene light transform is not representable"};
        auto &native = output.lights[output.count++];
        native.positionRange = {transform->columns[12], transform->columns[13],
                                transform->columns[14], light.range};
        native.colorIntensity = {light.color[0], light.color[1], light.color[2], light.intensity};
    }
    return output;
}
} // namespace
struct SceneRenderer::Impl {
    struct Frame {
        ScenePin version;
        Submission submission;
    };
    Context *owner{};
    std::array<Frame, 2> frames;
    std::array<MeshDraw, draw_limit> draws, ordered;
    std::array<MeshHistory, draw_limit> histories;
    std::array<std::size_t, draw_limit> order{};
    std::array<double, draw_limit> depths{};
};
SceneRenderer::SceneRenderer() : impl_(std::make_unique<Impl>()) {}
SceneRenderer::~SceneRenderer() = default;
std::variant<std::size_t, Failure> SceneRenderer::collect(Context &context) {
    if (impl_->owner && impl_->owner != &context)
        return Failure{"scene renderer belongs to another context"};
    std::size_t pending = 0;
    for (auto &frame : impl_->frames)
        if (frame.version) {
            const auto complete = context.submission_complete(frame.submission);
            if (const auto *failure = std::get_if<Failure>(&complete))
                return *failure;
            if (std::get<bool>(complete))
                frame = {};
            else
                ++pending;
        }
    return pending;
}
std::variant<Submission, Failure> SceneRenderer::draw(Context &context, ScenePin version,
                                                      const SceneView &view, SceneTargets targets,
                                                      TimelineWait wait,
                                                      std::span<const MeshDraw> extras) {
    if (!version)
        return Failure{"scene draw has no immutable version"};
    const auto finite = [](const auto &values) {
        return std::all_of(values.begin(), values.end(),
                           [](float value) { return std::isfinite(value); });
    };
    if (!finite(view.view_projection.columns) || !finite(view.light_view_projection.columns) ||
        !finite(view.camera_position) || !finite(view.key_direction_intensity) ||
        !finite(view.key_color))
        return Failure{"scene view must be finite"};
    if (!finite(view.root_transform.columns) || !rigid(view.root_transform))
        return Failure{"scene root must be a finite proper rigid local transform"};
    const auto *history = targets.motion_vectors ? view.history : nullptr;
    if (history && (!finite(history->view_projection.columns) ||
                    !finite(history->root_transform.columns) || !rigid(history->root_transform)))
        return Failure{"scene history must have a finite view and proper rigid root"};
    const auto collected = collect(context);
    if (const auto *failure = std::get_if<Failure>(&collected))
        return *failure;
    auto slot = std::find_if(impl_->frames.begin(), impl_->frames.end(),
                             [](const auto &frame) { return !frame.version; });
    if (slot == impl_->frames.end())
        return Failure{"scene frame pins are busy"};
    const auto package = version->package();
    if (!package || package->instances.empty() || package->instances.size() > draw_limit ||
        view.lod > 2)
        return Failure{"scene draw exceeds the fixed instance/LOD profile"};
    const auto instance_count = view.show_package ? package->instances.size() : 0U;
    if (extras.size() > draw_limit - instance_count)
        return Failure{"scene extras exceed the fixed draw profile"};
    const auto count = instance_count + extras.size();
    if (!view.material_factors.empty() && view.material_factors.size() != package->materials.size())
        return Failure{"scene material factor table must match the immutable package"};
    if (!view.material_flows.empty() && view.material_flows.size() != package->materials.size())
        return Failure{"scene material flow table must match the immutable package"};
    const auto unit = [](float value) { return std::isfinite(value) && value >= 0 && value <= 1; };
    for (const auto &factors : view.material_factors)
        if (!std::all_of(factors.base_color.begin(), factors.base_color.end(), unit) ||
            !unit(factors.metallic) || !unit(factors.roughness) ||
            !std::isfinite(factors.emissive_strength) || factors.emissive_strength < 0)
            return Failure{"scene material factors must be finite and within authored domains"};
    for (std::size_t i = 0; i < view.material_flows.size(); ++i) {
        const auto &flow = view.material_flows[i];
        if (!std::isfinite(flow.phase) || flow.phase < 0 || flow.phase >= 1 || !unit(flow.amount))
            return Failure{"scene emissive flow phase/amount must be finite within [0,1)/[0,1]"};
        if (flow.amount > 0 && package->materials[i].alpha != 2)
            return Failure{"scene emissive flow requires a blend material"};
    }
    shader::LightConstants point_lights{};
    if (view.show_package) {
        for (const auto &light : package->lights)
            if (light.type != 1)
                return Failure{"scene forward tier currently requires point-light definitions"};
        const auto selected_lights = lights(*package, view.root_transform);
        if (const auto *failure = std::get_if<Failure>(&selected_lights))
            return *failure;
        point_lights = std::get<shader::LightConstants>(selected_lights);
    }
    const assets::Material default_material{};
    for (std::size_t i = 0; i < instance_count; ++i) {
        const auto &instance = package->instances[i];
        const auto &primitive = package->primitives[instance.primitive];
        const auto &material = primitive.material == UINT32_MAX
                                   ? default_material
                                   : package->materials[primitive.material];
        if (primitive.lods.empty() || primitive.first_vertex > INT32_MAX)
            return Failure{"scene primitive has no representable indexed draw"};
        auto &draw = impl_->draws[i];
        draw = {};
        const auto lod = std::min(static_cast<std::size_t>(view.lod), primitive.lods.size() - 1);
        draw.first_index = primitive.lods[lod].first_index;
        draw.index_count = primitive.lods[lod].index_count;
        draw.vertex_offset = static_cast<std::int32_t>(primitive.first_vertex);
        const auto model = compose_root(view.root_transform, instance.transform);
        if (!model)
            return Failure{"rooted scene model is not representable"};
        draw.frame.model = *model;
        if (history) {
            const auto previous_model = compose_root(history->root_transform, instance.transform);
            if (!previous_model)
                return Failure{"history scene model is not representable"};
            const auto clip = compose_root(history->view_projection, previous_model->columns);
            if (!clip)
                return Failure{"history scene clip transform is not representable"};
            impl_->histories[i] = {*clip};
            draw.history = &impl_->histories[i];
        }
        const auto determinant = normal(draw.frame.model.columns, draw.frame.normalMatrix);
        if (!determinant)
            return Failure{"scene model normal transform is not representable"};
        draw.frame.viewProjection = view.view_projection;
        draw.frame.lightViewProjection = view.light_view_projection;
        draw.frame.cameraPosition = view.camera_position;
        draw.frame.keyDirectionIntensity = view.key_direction_intensity;
        draw.frame.keyColor = view.key_color;
        draw.facing = material.double_sided ? MeshFacing::both
                                            : (*determinant < 0 ? MeshFacing::clockwise
                                                                : MeshFacing::counter_clockwise);
        const auto *factors = primitive.material == UINT32_MAX || view.material_factors.empty()
                                  ? nullptr
                                  : &view.material_factors[primitive.material];
        draw.material.baseColor = factors ? factors->base_color : material.base_color;
        const auto emissive_strength =
            factors ? factors->emissive_strength : material.emissive_strength;
        for (std::size_t channel = 0; channel < 3; ++channel)
            draw.material.emissiveAlphaCutoff[channel] =
                material.emissive[channel] * emissive_strength;
        draw.material.emissiveAlphaCutoff[3] = material.alpha_cutoff;
        draw.material.metallicRoughnessNormalOcclusion = {
            factors ? factors->metallic : material.metallic,
            factors ? factors->roughness : material.roughness, material.normal_scale,
            material.occlusion_strength};
        draw.material.flags[0] = material.alpha;
        draw.material.flags[2] =
            (material.maps[2].texture == UINT32_MAX ? 1U : 0U) | (material.double_sided ? 2U : 0U);
        if (primitive.material != UINT32_MAX && !view.material_flows.empty()) {
            const auto &flow = view.material_flows[primitive.material];
            const auto amount = static_cast<std::uint32_t>(std::lround(flow.amount * 65535.0F));
            if (amount != 0) {
                const auto phase = static_cast<std::uint32_t>(flow.phase * 65536.0F);
                draw.material.flags[3] = (amount << 16U) | phase;
                const auto node = instance.source_node;
                draw.material.flags[2] |= ((node ^ (node >> 16U)) & 65535U) << 16U;
            }
        }
        for (std::size_t map = 0; map < 5; ++map) {
            const auto &reference = material.maps[map];
            draw.maps[map] = &targets.default_texture;
            if (reference.texture != UINT32_MAX) {
                const auto &texture = package->textures[reference.texture];
                draw.maps[map] = &version->images()[texture.image];
                draw.samplers[map] = sampler(
                    texture.sampler == UINT32_MAX ? nullptr : &package->samplers[texture.sampler]);
                if (reference.uv_set == 1)
                    draw.material.flags[1] |= 1U << map;
            }
        }
        std::array<double, 4> center{0, 0, 0, 1};
        for (std::size_t row = 0; row < 3; ++row) {
            center[row] = draw.frame.model.columns[12 + row];
            for (std::size_t column = 0; column < 3; ++column)
                center[row] += static_cast<double>(draw.frame.model.columns[column * 4 + row]) *
                               (static_cast<double>(primitive.bounds.minimum[column]) +
                                primitive.bounds.maximum[column]) *
                               .5;
        }
        double z = 0, w = 0;
        for (std::size_t column = 0; column < 4; ++column) {
            z += view.view_projection.columns[column * 4 + 2] * center[column];
            w += view.view_projection.columns[column * 4 + 3] * center[column];
        }
        impl_->depths[i] = w == 0 ? std::numeric_limits<double>::max() : z / w;
        impl_->order[i] = i;
    }
    for (std::size_t i = 0; i < extras.size(); ++i) {
        const auto &extra = extras[i];
        if (!extra.vertices || !extra.indices || extra.material.flags[0] > 1)
            return Failure{"scene extras require explicit opaque/masked geometry"};
        const auto slot_index = instance_count + i;
        auto &draw = impl_->draws[slot_index];
        draw = extra;
        draw.frame.viewProjection = view.view_projection;
        draw.frame.lightViewProjection = view.light_view_projection;
        draw.frame.cameraPosition = view.camera_position;
        draw.frame.keyDirectionIntensity = view.key_direction_intensity;
        draw.frame.keyColor = view.key_color;
        impl_->depths[slot_index] = 0;
        impl_->order[slot_index] = slot_index;
    }
    std::sort(impl_->order.begin(), impl_->order.begin() + static_cast<std::ptrdiff_t>(count),
              [&](std::size_t a, std::size_t b) {
                  const bool transparent_a = impl_->draws[a].material.flags[0] == 2,
                             transparent_b = impl_->draws[b].material.flags[0] == 2;
                  if (transparent_a != transparent_b)
                      return !transparent_a;
                  if (transparent_a && impl_->depths[a] != impl_->depths[b])
                      return impl_->depths[a] > impl_->depths[b];
                  return a < b;
              });
    for (std::size_t i = 0; i < count; ++i)
        impl_->ordered[i] = impl_->draws[impl_->order[i]];
    const MeshPass pass{version->vertices(),
                        version->indices(),
                        targets.color,
                        targets.depth,
                        targets.shadow,
                        targets.irradiance,
                        targets.prefiltered,
                        targets.brdf,
                        point_lights,
                        std::span(impl_->ordered).first(count),
                        wait,
                        true,
                        {},
                        targets.motion_vectors,
                        view.nebula};
    auto result = context.draw_mesh(pass);
    if (const auto *submission = std::get_if<Submission>(&result)) {
        impl_->owner = &context;
        slot->version = std::move(version);
        slot->submission = *submission;
    }
    return result;
}
} // namespace ngen::render
