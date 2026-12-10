#pragma once
#include <aseba/flatbuffers/thymio_generated.h>

namespace mobsya {

class fb_message_ptr {
public:
    fb_message_ptr() : m_msg(nullptr) {}
    fb_message_ptr(const fb_message_ptr&) = delete;
    fb_message_ptr(fb_message_ptr&& other) : m_data(std::move(other.m_data)), m_msg(other.m_msg) {
        other.m_msg = nullptr;
    }
    static fb_message_ptr verify(std::vector<uint8_t>&& data) {
        if(data.empty())
            return {};
        flatbuffers::Verifier verifier(data.data(), data.size());
        if(!fb::VerifyMessageBuffer(verifier))
            return {};
        // Use GetRoot directly to avoid the Windows GetMessage macro.
        const auto* root = flatbuffers::GetRoot<fb::Message>(data.data());
        const auto type = root->message_type();
        if(type != fb::AnyMessage::NONE && type <= fb::AnyMessage::MAX && !root->message())
            return {};
        return fb_message_ptr(std::move(data), root);
    }

    operator bool() const {
        return m_msg;
    }

    const fb::Message* operator->() const {
        return m_msg;
    }

    const fb::Message& operator*() const {
        return *m_msg;
    }

    fb::AnyMessage message_type() const {
        return m_msg->message_type();
    }

    template <typename T>
    const T* as() const {
        return m_msg->message_as<T>();
    }

private:
    fb_message_ptr(std::vector<uint8_t>&& data, const fb::Message* root)
        : m_data(std::move(data)), m_msg(root) {}

    std::vector<uint8_t> m_data;
    const fb::Message* m_msg;
};

struct tagged_detached_flatbuffer {
    flatbuffers::DetachedBuffer buffer;
    mobsya::fb::AnyMessage tag;
};

template <typename MessageType>
tagged_detached_flatbuffer wrap_fb(flatbuffers::FlatBufferBuilder& fb, const flatbuffers::Offset<MessageType>& offset) {
    constexpr auto type = mobsya::fb::AnyMessageTraits<MessageType>::enum_value;
    auto rootOffset = mobsya::fb::CreateMessage(fb, type, offset.Union());
    fb.Finish(rootOffset);
    auto x = fb.Release();
    return tagged_detached_flatbuffer{std::move(x), type};
}

}  // namespace mobsya
