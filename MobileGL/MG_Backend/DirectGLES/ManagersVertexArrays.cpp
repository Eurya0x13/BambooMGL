// MobileGL - MobileGL/MG_Backend/DirectGLES/ManagersVertexArrays.cpp
// Copyright (c) 2025-2026 MobileGL-Dev
// Copyright (c) 2026 Eurya0x13
// Licensed under the GNU Lesser General Public License v3.0:
//   https://www.gnu.org/licenses/gpl-3.0.txt
//   https://www.gnu.org/licenses/lgpl-3.0.txt
// SPDX-License-Identifier: LGPL-3.0-only
// End of Source File Header

#include "ManagersInternal.h"

namespace MobileGL::MG_Backend::DirectGLES {

    namespace VertexArrayImpl {
        namespace {
            SizeT GetDataTypeSize(DataType type) {
                switch (type) {
                case DataType::Int8:
                case DataType::Uint8:
                    return 1;
                case DataType::Int16:
                case DataType::Uint16:
                case DataType::Float16:
                    return 2;
                case DataType::Int32:
                case DataType::Uint32:
                case DataType::Float32:
                case DataType::Fixed32:
                    return 4;
                case DataType::Float64:
                    return 8;
                default:
                    return 0;
                }
            }

            // Tightly-packed byte size of one vertex element: 4 for the 2_10_10_10 types and GL_BGRA
            // (one 32-bit word / 4 bytes), componentSize * size otherwise. 0 for unknown types.
            SizeT GetAttributeByteSize(DataType type, int size, Bool isBgra) {
                if (type == DataType::Int2101010Rev || type == DataType::Uint2101010Rev || isBgra) {
                    return 4;
                }
                const SizeT componentSize = GetDataTypeSize(type);
                return componentSize == 0 ? 0 : componentSize * static_cast<SizeT>(size);
            }

            // Deinterleaves elementCount elements of componentCount doubles into a tightly packed
            // float32 stream - the fetch half of the fp64 demotion the shader side already does
            // unconditionally (DemoteFloat64Pass). GL byte strides and offsets are arbitrary, so
            // no component carries an 8-byte alignment guarantee and each is copied out before it
            // is narrowed.
            void NarrowDoubleStreamToFloat32(const Uint8* sourceBase, SizeT sourceStride, SizeT componentCount,
                                             SizeT elementCount, Vector<Float>& outData) {
                outData.resize(elementCount * componentCount);
                for (SizeT element = 0; element < elementCount; ++element) {
                    const Uint8* sourceElement = sourceBase + element * sourceStride;
                    Float* destinationElement = outData.data() + element * componentCount;
                    for (SizeT component = 0; component < componentCount; ++component) {
                        Double value = 0.0;
                        Memcpy(&value, sourceElement + component * sizeof(Double), sizeof(Double));
                        destinationElement[component] = static_cast<Float>(value);
                    }
                }
            }

            // GL_BGRA as a vertex SIZE is desktop-only - ES rejects it outright - and it means
            // nothing more than "the element's first and third components are stored swapped".
            // So the element is put back in RGBA order and fetched as an ordinary size-4 array of
            // the same type: for GL_UNSIGNED_BYTE the first and third BYTES swap, for the two
            // 2_10_10_10_REV types the 10-bit fields in bits 0-9 and 20-29 (the core spec's packed
            // component layout: with BGRA, x comes from bits 20-29 and z from bits 0-9). The 2-bit
            // w field and the middle field stay where they are. Elements are copied word-wise, so
            // no source alignment is assumed; the output is tightly packed, one word per element.
            void SwizzleBgraElementToRgba(Uint8* element, DataType type) {
                if (type == DataType::Uint8) {
                    std::swap(element[0], element[2]);
                    return;
                }
                Uint32 word = 0;
                Memcpy(&word, element, sizeof(word));
                constexpr Uint32 kField = 0x3FFu;
                const Uint32 low = word & kField;
                const Uint32 high = (word >> 20) & kField;
                word = (word & ~(kField | (kField << 20))) | high | (low << 20);
                Memcpy(element, &word, sizeof(word));
            }

            void SwizzleBgraStreamToRgba(const Uint8* sourceBase, SizeT sourceStride, SizeT elementCount, DataType type,
                                         Vector<Uint8>& outData) {
                outData.resize(elementCount * 4);
                for (SizeT element = 0; element < elementCount; ++element) {
                    Uint8* destination = outData.data() + element * 4;
                    Memcpy(destination, sourceBase + element * sourceStride, 4);
                    SwizzleBgraElementToRgba(destination, type);
                }
            }
        } // namespace

        namespace {
            using Frontend = MG_State::GLState::VertexArrayObject;
            using Buffer = MG_State::GLState::BufferObject;
            struct VaoInstances {
                UnorderedMap<Uint64, UniquePtr<BackendVertexArrayObject>> twins;
                Uint64 lastContext = 0;
                BackendVertexArrayObject* lastTwin = nullptr;
            };
            auto& LiveVertexArrays() {
                static auto* instances = new Vector<WeakPtr<VaoInstances>>();
                return *instances;
            }
            struct RetiredObjects {
                TwinKey owner;
                Uint64 context;
                Uint vao;
                Array<Uint, Frontend::MAX_VERTEX_ATTRIBS> buffers;
            };
            auto& RetiredVertexArrays() {
                static auto* retired = new Vector<RetiredObjects>();
                return *retired;
            }
            TwinKey ObjectOwner() {
                TwinKey key;
                CurrentTwinKey(&key);
                return key;
            }
            void DeleteVertexObjects(RetiredObjects& entry, Uint64 current, const TwinKey& owner) {
                if (entry.vao && entry.context == current) {
                    NoteVAOIdDeleted(entry.vao);
                    g_GLESFuncs.glDeleteVertexArrays(1, &entry.vao);
                    entry.vao = 0;
                }
                if (entry.owner == owner) {
                    for (auto& id : entry.buffers)
                        BufferImpl::DeleteRawBufferId(id);
                }
            }
        } // namespace


        Buffer* BoundIndexBuffer() {
            if (auto* clientIndices = DirectGLESHotTls().clientIndices) return clientIndices;
            const auto* context = MG_State::pGLContext.get();
            const auto* vao = context ? context->GetBoundVertexArrayRaw() : nullptr;
            return vao ? vao->GetIndexBufferBindingSlot().GetBoundObject().get() : nullptr;
        }

        BackendVertexArrayObject* GetVaoTwin(const Frontend* vao) {
            const Uint64 current = CurrentNativeContextSerial();
            if (!vao || !current) return nullptr;
            if (!RetiredVertexArrays().empty()) {
                const auto owner = ObjectOwner();
                std::erase_if(RetiredVertexArrays(), [&](auto& entry) {
                    DeleteVertexObjects(entry, current, owner);
                    return !entry.vao &&
                           std::none_of(entry.buffers.begin(), entry.buffers.end(), [](Uint id) { return id != 0; });
                });
            }
            auto& storage = vao->BackendVertexArrays();
            if (!storage) {
                auto instances = MakeShared<VaoInstances>();
                auto& live = LiveVertexArrays();
                if (live.size() % 128 == 0) std::erase_if(live, [](const auto& entry) { return entry.expired(); });
                live.push_back(instances);
                storage = std::move(instances);
            }
            auto& instances = *static_cast<VaoInstances*>(storage.get());
            if (instances.lastContext == current) return instances.lastTwin;
            auto& twin = instances.twins[current];
            if (!twin) twin = MakeUnique<BackendVertexArrayObject>();
            instances.lastContext = current;
            instances.lastTwin = twin.get();
            return twin.get();
        }

        void OnNativeContextDestroyed(Uint64 serial) {
            if (!serial) return;
            std::erase_if(LiveVertexArrays(), [&](auto& weak) {
                auto instances = weak.lock();
                if (!instances) return true;
                const auto it = instances->twins.find(serial);
                if (it != instances->twins.end()) {
                    it->second->RetireContext();
                    instances->twins.erase(it);
                }
                if (instances->lastContext == serial) {
                    instances->lastContext = 0;
                    instances->lastTwin = nullptr;
                }
                return false;
            });
            for (auto& entry : RetiredVertexArrays())
                if (entry.context == serial) entry.vao = 0;
        }

        void OnShareGroupDestroyed(const TwinKey& key) {
            std::erase_if(RetiredVertexArrays(), [&](const auto& entry) { return entry.owner == key; });
        }

        BackendVertexArrayObject::BackendVertexArrayObject() {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            m_convertedAttributeBufferIds.fill(0);
            g_GLESFuncs.glGenVertexArrays(1, &m_backendVAOId);
            m_nativeContextSerial = CurrentNativeContextSerial();
            m_owner = ObjectOwner();
            if (m_backendVAOId == 0) {
                MGLOG_E_ONCE("Failed to generate vertex array object.");
                MGLOG_E_ONCE("ES glGetError(): %s", MG_Util::ConvertGLEnumToString(g_GLESFuncs.glGetError()).c_str());
            } else {
                MGLOG_D("Generated vertex array object with ID: %u.", m_backendVAOId);
            }
        }

        BackendVertexArrayObject::~BackendVertexArrayObject() {
            ReleaseDriverObjects(false);
        }

        void BackendVertexArrayObject::RetireContext() {
            ReleaseDriverObjects(true);
        }

        void BackendVertexArrayObject::ReleaseDriverObjects(Bool contextDead) {
            RetiredObjects entry{m_owner, m_nativeContextSerial, contextDead ? 0u : m_backendVAOId,
                                 m_convertedAttributeBufferIds};
            m_backendVAOId = 0;
            m_convertedAttributeBufferIds.fill(0);
            // Teardown of a context can run under the native registry lock. Defer
            // its shared scratch buffers to a current context in the same group.
            if (InProcessTeardown() || (!entry.vao && std::ranges::none_of(entry.buffers, [](Uint id) { return id; })))
                return;
            if (!contextDead && IsBackendContextCurrentOnThisThread())
                DeleteVertexObjects(entry, CurrentNativeContextSerial(), ObjectOwner());
            if (entry.vao || std::any_of(entry.buffers.begin(), entry.buffers.end(), [](Uint id) { return id; }))
                RetiredVertexArrays().push_back(entry);
        }

        namespace {
            Uint g_boundBackendVAOId = 0;
            Bool g_boundBackendVAOKnown = false;
        } // namespace

        void BindBackendVAOId(Uint id) {
            if (g_boundBackendVAOKnown && g_boundBackendVAOId == id) {
                return;
            }
            g_GLESFuncs.glBindVertexArray(id);
            g_boundBackendVAOId = id;
            g_boundBackendVAOKnown = true;
        }

        void InvalidateVAOBindingCache() {
            g_boundBackendVAOKnown = false;
        }

        void NoteVAOIdDeleted(Uint id) {
            if (g_boundBackendVAOKnown && g_boundBackendVAOId == id) {
                g_boundBackendVAOId = 0; // glDeleteVertexArrays reverts a bound VAO to 0
            }
        }

        void BackendVertexArrayObject::Bind() const {
#ifdef TRACY_ENABLE
            ZoneScopedC(TRACY_ZONECOLOR_BACKEND);
#endif
            BindBackendVAOId(m_backendVAOId);
        }

        // P15: the driver-VAO shadow (Managers.h). Callers have bound this twin's VAO.

        namespace {
            inline Bool VaoShadowOn() {
                return MG_Config::Features.EsprytVaoShadow != MG_Config::QuirkOverride::ForceOff;
            }
        } // namespace

        void BackendVertexArrayObject::HostSetEnabled(Uint index, Bool enabled) {
            if (index >= static_cast<Uint>(g_GLESCapabilities.MaxVertexAttribs)) return;
            const Uint32 bit = 1u << index;
            if (VaoShadowOn() && (m_hostEnabledKnownMask & bit) && ((m_hostEnabledMask & bit) != 0) == enabled) return;
            if (enabled)
                g_GLESFuncs.glEnableVertexAttribArray(index);
            else
                g_GLESFuncs.glDisableVertexAttribArray(index);
            m_hostEnabledKnownMask |= bit;
            m_hostEnabledMask = enabled ? (m_hostEnabledMask | bit) : (m_hostEnabledMask & ~bit);
        }

        void BackendVertexArrayObject::HostSetDivisor(Uint index, Uint32 divisor) {
            const Uint32 bit = 1u << index;
            if (VaoShadowOn() && (m_hostDivisorKnownMask & bit) && m_hostDivisor[index] == divisor) return;
            g_GLESFuncs.glVertexAttribDivisor(index, divisor);
            m_hostDivisorKnownMask |= bit;
            m_hostDivisor[index] = divisor;
        }

        void BackendVertexArrayObject::HostForgetAll() {
            m_hostEnabledKnownMask = 0;
            m_hostDivisorKnownMask = 0;
        }

        inline Bool HasVertexBindingApi() {
            return g_GLESCapabilities.SupportsVertexBinding;
        }

        Bool BackendUsesNativeBaseInstance() {
            return g_GLESCapabilities.SupportsBaseInstance;
        }

        static Bool NeedsVertexConversion(const MG_State::GLState::VertexAttribute& attribute) {
            return attribute.IsLong || attribute.IsBgra || attribute.Type == DataType::Float64 ||
                   attribute.Type == DataType::Fixed32 || attribute.Type == DataType::Int2101010Rev;
        }

        Bool BackendVertexArrayObject::SyncSeparateBindings(const Frontend& vao, Uint32 baseInstance,
                                                            Uint32 retypeMask) {
            const auto& caps = g_GLESCapabilities;
            if (!caps.SupportsVertexBinding || DirectGLESHotTls().clientVertices) return false;
            const auto& attributes = vao.GetAllAttributes();
            for (Uint i = 0; i < attributes.size(); ++i) {
                const auto& attribute = attributes[i];
                if (!attribute.Enabled) continue;
                const Uint binding = vao.GetAttributeBindingIndex(i);
                if (i >= static_cast<Uint>(caps.MaxVertexAttribs) || !attribute.Buffer ||
                    NeedsVertexConversion(attribute) || binding >= caps.MaxVertexBindings ||
                    vao.GetAttributeRelativeOffset(i) > caps.MaxVertexRelativeOffset)
                    return false;
                const auto& point = vao.GetBindingPoint(binding);
                if (point.Buffer.get() != attribute.Buffer || point.Stride < 0 ||
                    static_cast<Uint>(point.Stride) > caps.MaxVertexBindingStride ||
                    point.Offset > static_cast<SizeT>(std::numeric_limits<GLintptr>::max()) ||
                    (point.Divisor && baseInstance &&
                     static_cast<SizeT>(baseInstance) >
                         (static_cast<SizeT>(std::numeric_limits<GLintptr>::max()) - point.Offset) /
                             std::max(point.Stride, 1)))
                    return false;
            }

            if (!m_separate) {
                m_formats = {};
                m_bindings = {};
            }
            Uint32 updatedBindings = 0;
            for (Uint i = 0; i < attributes.size(); ++i) {
                const auto& attribute = attributes[i];
                auto* buffer = BufferImpl::FindBufferResource(attribute.Buffer);
                const Bool enabled = attribute.Enabled && buffer && buffer->id;
                HostSetEnabled(i, enabled);
                if (!enabled) {
                    if (attribute.Enabled) m_disabledEnabledAttribMask |= 1u << i;
                    continue;
                }

                const Uint binding = vao.GetAttributeBindingIndex(i);
                const AttributeFormat format{attribute.Size,
                                             IntegerAttribTypeForInput(MG_Util::ConvertDataTypeToGLEnum(attribute.Type),
                                                                       (retypeMask & (1u << i)) != 0),
                                             attribute.Normalized,
                                             attribute.IsInteger,
                                             vao.GetAttributeRelativeOffset(i),
                                             binding};
                if (m_formats[i] != format) {
                    if (format.integer)
                        g_GLESFuncs.glVertexAttribIFormat(i, format.size, format.type, format.relativeOffset);
                    else
                        g_GLESFuncs.glVertexAttribFormat(i, format.size, format.type, format.normalized,
                                                         format.relativeOffset);
                    g_GLESFuncs.glVertexAttribBinding(i, binding);
                    m_formats[i] = format;
                }
                if (updatedBindings & (1u << binding)) continue;
                updatedBindings |= 1u << binding;
                const auto& point = vao.GetBindingPoint(binding);
                const SizeT offset =
                    point.Offset + (point.Divisor ? static_cast<SizeT>(baseInstance) * point.Stride : 0);
                auto& previous = m_bindings[binding];
                if (previous.id != buffer->id || previous.offset != offset || previous.stride != point.Stride)
                    g_GLESFuncs.glBindVertexBuffer(binding, buffer->id, offset, point.Stride);
                if (previous.divisor != point.Divisor) g_GLESFuncs.glVertexBindingDivisor(binding, point.Divisor);
                previous = {buffer->id, offset, point.Stride, point.Divisor};
            }
            m_activeSeparateBindings = updatedBindings;
            return true;
        }

        Bool BackendVertexArrayObject::SyncIndexedBindings(const Frontend& vao, Uint32 changedBindings,
                                                           const Buffer* changedIndex, Bool& cacheAcrossPreparations) {
            if (m_bufferIdGeneration != BufferImpl::g_bufferBackendIdGeneration) return false;
            if (!m_separate || !CanBindForNativeIndexedDraw() || vao.UsesClientAttributes()) return false;
            auto* index = BufferImpl::FindBufferResource(changedIndex);
            if (changedIndex && (!BufferImpl::IsBufferDrawClean(changedIndex, index) || index->persistentMapped))
                return false;
            if (index && cacheAcrossPreparations) cacheAcrossPreparations = BufferImpl::IsIndexedBatchBuffer(*index);

            changedBindings &= m_activeSeparateBindings;
            Array<BufferImpl::GLESBufferResource*, Frontend::MAX_VERTEX_ATTRIB_BINDINGS> resources;
            for (Uint32 remaining = changedBindings; remaining; remaining &= remaining - 1) {
                const Uint binding = std::countr_zero(remaining);
                const auto& point = vao.GetBindingPoint(binding);
                auto* resource = BufferImpl::FindBufferResource(point.Buffer.get());
                if (!BufferImpl::IsBufferDrawClean(point.Buffer.get(), resource) || resource->persistentMapped ||
                    point.Stride < 0 || static_cast<Uint>(point.Stride) > g_GLESCapabilities.MaxVertexBindingStride ||
                    point.Offset > static_cast<SizeT>(std::numeric_limits<GLintptr>::max()))
                    return false;
                if (cacheAcrossPreparations) cacheAcrossPreparations = BufferImpl::IsIndexedBatchBuffer(*resource);
                resources[binding] = resource;
            }

            Bind();
            for (Uint32 remaining = changedBindings; remaining; remaining &= remaining - 1) {
                const Uint binding = std::countr_zero(remaining);
                const auto& point = vao.GetBindingPoint(binding);
                auto& resource = *resources[binding];
                auto& previous = m_bindings[binding];
                if (previous.id != resource.id || previous.offset != point.Offset || previous.stride != point.Stride)
                    g_GLESFuncs.glBindVertexBuffer(binding, resource.id, point.Offset, point.Stride);
                previous = {resource.id, point.Offset, point.Stride, point.Divisor};
                BufferImpl::MarkBufferDrawRole(&resource, BufferImpl::kBufferDrawRoleVertex);
            }
            if (index) {
                if (m_indexId != index->id) BufferImpl::BindBufferId(GL_ELEMENT_ARRAY_BUFFER, index->id);
                m_indexId = index->id;
                BufferImpl::MarkBufferDrawRole(index, BufferImpl::kBufferDrawRoleIndex);
            }
            if (m_configVersion != vao.GetConfigVersion() || index) m_resolvedDrawBuffers.valid = false;
            m_configVersion = vao.GetConfigVersion();
            return true;
        }

        void BackendVertexArrayObject::Sync(const Frontend& vao, const IntegerAttributePlan& plan, Uint32 baseInstance,
                                            Buffer* index) {
            const Uint64 idGeneration = BufferImpl::g_bufferBackendIdGeneration;
            const auto* indexResource = BufferImpl::FindBufferResource(index);
            const Uint indexId = indexResource ? indexResource->id : 0;
            const Uint64 config = vao.GetConfigVersion();
            const Uint32 retype = HeldIntegerRetype(m_retypeMask, plan);
            const auto& tls = DirectGLESHotTls();
            const Bool client = tls.clientVertices || tls.clientIndices;
            const Bool arraysDirty = !m_synced || config != m_configVersion || m_conversion || m_client || client ||
                                     idGeneration != m_bufferIdGeneration || retype != m_retypeMask ||
                                     baseInstance != m_baseInstance;
            if (!arraysDirty && m_indexId == indexId) return;
            vao.GetNativeIndexedDraw().BackendVaoId = 0;
            Bind();

            if (arraysDirty) {
                if (idGeneration != m_bufferIdGeneration) {
                    m_formats = {};
                    m_bindings = {};
                }
                m_disabledEnabledAttribMask = 0;
                m_conversion = false;
                const Bool separate = SyncSeparateBindings(vao, baseInstance, retype);
                if (!separate) {
                    if (m_separate) HostForgetAll();
                    const auto& attributes = vao.GetAllAttributes();
                    for (Uint i = 0; i < attributes.size(); ++i) {
                        const auto& attribute = attributes[i];
                        Buffer* buffer = attribute.Buffer;
                        if (!buffer && tls.clientVertices) buffer = (*tls.clientVertices)[i];
                        const auto* resource = BufferImpl::FindBufferResource(buffer);
                        Bool enabled = i < static_cast<Uint>(g_GLESCapabilities.MaxVertexAttribs) &&
                                       attribute.Enabled && resource && resource->id;
                        if (enabled && NeedsVertexConversion(attribute) &&
                            (attribute.IsBgra || attribute.Type == DataType::Float64 || attribute.IsLong)) {
                            m_conversion = true;
                            enabled = SyncConvertedAttribute(i, attribute, *buffer, baseInstance);
                            m_hostDivisorKnownMask &= ~(1u << i);
                            if (enabled) HostSetDivisor(i, attribute.Divisor);
                        } else if (enabled) {
                            const SizeT offset =
                                (attribute.Buffer ? attribute.Offset : 0) +
                                (attribute.Divisor ? static_cast<SizeT>(baseInstance) * attribute.Stride : 0);
                            const GLenum type = IntegerAttribTypeForInput(
                                MG_Util::ConvertDataTypeToGLEnum(attribute.Type), (retype & (1u << i)) != 0);
                            if (attribute.Stride == 0 && HasVertexBindingApi()) {
                                if (attribute.IsInteger)
                                    g_GLESFuncs.glVertexAttribIFormat(i, attribute.Size, type, 0);
                                else
                                    g_GLESFuncs.glVertexAttribFormat(i, attribute.Size, type, attribute.Normalized, 0);
                                g_GLESFuncs.glVertexAttribBinding(i, i);
                                g_GLESFuncs.glBindVertexBuffer(i, resource->id, offset, 0);
                                m_hostDivisorKnownMask &= ~(1u << i);
                            } else {
                                BufferImpl::BindBufferId(GL_ARRAY_BUFFER, resource->id);
                                if (attribute.IsInteger)
                                    g_GLESFuncs.glVertexAttribIPointer(i, attribute.Size, type, attribute.Stride,
                                                                       reinterpret_cast<const void*>(offset));
                                else
                                    g_GLESFuncs.glVertexAttribPointer(i, attribute.Size, type, attribute.Normalized,
                                                                      attribute.Stride,
                                                                      reinterpret_cast<const void*>(offset));
                            }
                            HostSetDivisor(i, attribute.Divisor);
                        }
                        HostSetEnabled(i, enabled);
                        if (attribute.Enabled && !enabled) m_disabledEnabledAttribMask |= 1u << i;
                    }
                }
                m_separate = separate;
                m_configVersion = config;
                m_baseInstance = baseInstance;
                m_retypeMask = retype;
                m_client = client;
                m_plain = !client && !m_conversion && !m_disabledEnabledAttribMask;
            }

            if (!m_synced || m_indexId != indexId || idGeneration != m_bufferIdGeneration) {
                BufferImpl::BindBufferId(GL_ELEMENT_ARRAY_BUFFER, indexId);
                m_indexId = indexId;
            }
            m_bufferIdGeneration = idGeneration;
            m_synced = true;
        }

        Bool BackendVertexArrayObject::SyncConvertedAttribute(Uint attribIndex,
                                                              const MG_State::GLState::VertexAttribute& attrib,
                                                              Buffer& buffer, Uint32 fetchBaseInstance) {
            const Bool bgra = attrib.IsBgra && !attrib.IsInteger;
            const DataType sourceType = attrib.Type;
            if ((!bgra && sourceType != DataType::Float64) || attrib.Size < 1 || attrib.Size > 4) return false;
            const SizeT sourceSize = buffer.GetSize();
            const SizeT sourceOffset = attrib.Buffer ? attrib.Offset : 0;
            if (sourceOffset >= sourceSize) return false;
            // A BGRA element is always one 32-bit word, and so is its RGBA replacement; a 64-bit
            // element narrows to the float32 vector of the same component count.
            const SizeT componentCount = static_cast<SizeT>(attrib.Size);
            const SizeT sourceElementSize = bgra ? 4 : componentCount * sizeof(Double);
            const SizeT convertedElementSize = bgra ? 4 : componentCount * sizeof(Float);
            const SizeT available = sourceSize - sourceOffset;
            if (available < sourceElementSize) {
                return false;
            }

            const Bool neverAdvances = attrib.Stride <= 0;
            const SizeT sourceStride = neverAdvances ? sourceElementSize : static_cast<SizeT>(attrib.Stride);
            const SizeT elementCount = neverAdvances ? 1 : ((available - sourceElementSize) / sourceStride) + 1;

            const SizeT firstElement = (fetchBaseInstance != 0 && attrib.Divisor != 0 && !neverAdvances)
                                           ? static_cast<SizeT>(fetchBaseInstance)
                                           : 0;
            if (firstElement >= elementCount) {
                return false;
            }

            // Readback advances the shadow serial. An outstanding write outside
            // this stream does not invalidate an otherwise reusable conversion.
            const SizeT sourceBytes = (elementCount - 1) * sourceStride + sourceElementSize;
            if (!buffer.SyncGpuWrites(sourceOffset, sourceBytes)) return false;
            const Uint8* sourceBase = buffer.MappedData();
            if (!sourceBase) return false;

            auto& stream = m_convertedAttributeStreams[attribIndex];
            Uint& convertedBufferId = m_convertedAttributeBufferIds[attribIndex];
            const Uint64 sourceSerial = buffer.GetChangeSerial();
            const Bool memoHit = stream.valid && convertedBufferId != 0 && !buffer.IsBackendPersistentMapped() &&
                                 !buffer.HasLiveHostWrites() && stream.sourceLifetime == buffer.GetLifetimeId() &&
                                 stream.sourceChangeSerial == sourceSerial && stream.sourceOffset == sourceOffset &&
                                 stream.sourceStride == sourceStride && stream.bgra == bgra &&
                                 stream.sourceType == attrib.Type && stream.componentCount == componentCount &&
                                 stream.elementCount == elementCount;
            if (!memoHit) {
                if (convertedBufferId == 0) {
                    g_GLESFuncs.glGenBuffers(1, &convertedBufferId);
                    if (convertedBufferId == 0) {
                        MGLOG_E_ONCE("Failed to create the scratch buffer for the converted vertex array at "
                                     "attribute %u.",
                                     attribIndex);
                        return false;
                    }
                }
                Vector<Float> narrowed;
                Vector<Uint8> swizzled;
                const void* convertedData = nullptr;
                SizeT convertedBytes = 0;
                if (bgra) {
                    SwizzleBgraStreamToRgba(sourceBase + sourceOffset, sourceStride, elementCount, sourceType,
                                            swizzled);
                    convertedData = swizzled.data();
                    convertedBytes = swizzled.size();
                } else {
                    NarrowDoubleStreamToFloat32(sourceBase + sourceOffset, sourceStride, componentCount, elementCount,
                                                narrowed);
                    convertedData = narrowed.data();
                    convertedBytes = narrowed.size() * sizeof(Float);
                }
                BufferImpl::BindBufferId(GL_ARRAY_BUFFER, convertedBufferId);
                g_GLESFuncs.glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(convertedBytes), convertedData,
                                         GL_STREAM_DRAW);
                stream.valid = true;
                stream.sourceLifetime = buffer.GetLifetimeId();
                stream.sourceChangeSerial = sourceSerial;
                stream.sourceOffset = sourceOffset;
                stream.sourceStride = sourceStride;
                stream.bgra = bgra;
                stream.sourceType = attrib.Type;
                stream.componentCount = componentCount;
                stream.elementCount = elementCount;
                MGLOG_D("DirectGLES: converted the %s vertex array at attribute %u, %zu element(s).",
                        bgra ? "BGRA" : "64-bit", attribIndex, elementCount);
            }

            // What the converted stream is to the driver. The swizzled BGRA stream keeps its
            // source type and `normalized` (GL accepts BGRA only normalized, and a packed type's
            // signedness is the type's own). The narrowed stream is float32, and `normalized` is
            // deliberately GL_FALSE there rather than attrib.Normalized: GL ignores it for
            // floating-point array types, and honoring it would scale the fetched values.
            const GLint convertedSize = bgra ? 4 : static_cast<GLint>(attrib.Size);
            const GLenum convertedType = bgra ? MG_Util::ConvertDataTypeToGLEnum(sourceType) : GL_FLOAT;
            const GLboolean convertedNormalized = (bgra && attrib.Normalized) ? GL_TRUE : GL_FALSE;
            if (neverAdvances) {
                // Only the binding-point API can say "stride 0".
                if (!HasVertexBindingApi()) {
                    return false;
                }
                g_GLESFuncs.glVertexAttribFormat(attribIndex, convertedSize, convertedType, convertedNormalized, 0);
                g_GLESFuncs.glVertexAttribBinding(attribIndex, attribIndex);
                g_GLESFuncs.glBindVertexBuffer(attribIndex, convertedBufferId, 0, 0);
                return true;
            }

            BufferImpl::BindBufferId(GL_ARRAY_BUFFER, convertedBufferId);
            g_GLESFuncs.glVertexAttribPointer(attribIndex, convertedSize, convertedType, convertedNormalized,
                                              static_cast<GLsizei>(convertedElementSize),
                                              (const void*)(firstElement * convertedElementSize));
            return true;
        }

    } // namespace VertexArrayImpl
} // namespace MobileGL::MG_Backend::DirectGLES
