/**
 * @file Protocol.h
 * @brief LPD 文件传输二进制协议定义
 *
 * 协议格式:
 *   MessageHeader (12B) + FileMeta (12B) + file_name + file_data
 *
 * 魔数 "LPDC" 区分于 Audio_Video 的 "CCTC"。
 */

#ifndef LPD_CLIENT_PROTOCOL_H
#define LPD_CLIENT_PROTOCOL_H

#include <cstdint>
#include <cstring>

namespace lpd {
namespace protocol {

/** 消息类型 */
enum class MessageType : std::uint16_t {
    kKeepAlive    = 0,   /**< 心跳保活 */
    kFileTransfer = 1,   /**< 文件传输 */
    kBye          = 2,   /**< 服务器通知关闭 */
};

/** 协议魔数 */
static const char kMessageMagic[4] = {'L', 'P', 'D', 'C'};

/** 协议常量 */
static constexpr std::uint32_t kMaxPayloadLength = 512ULL * 1024 * 1024;  // 512MB
static constexpr std::size_t kMaxFileNameLength = 512;                     // 最大文件名长度

#pragma pack(push, 1)

/**
 * 消息头部 (12 字节)
 *
 * 所有消息的统一前缀，用于消息类型识别和载荷长度定界。
 */
struct MessageHeader {
    char head_id[4];              /**< 魔数 "LPDC" */
    std::uint16_t message_type;   /**< @see MessageType */
    std::uint16_t sub_type;       /**< 子类型，保留 */
    std::uint32_t payload_length; /**< 后续载荷总长度（字节） */
};

/**
 * 文件元数据 (12 字节)
 *
 * 紧跟在 MessageHeader 之后，描述后续文件名和文件内容。
 * payload_length = sizeof(FileMeta) + name_len + file_size
 */
struct FileMeta {
    std::uint64_t file_size;      /**< 文件内容字节数 */
    std::uint32_t name_len;       /**< 文件名长度（字节，不含 '\0'） */
};

#pragma pack(pop)

/** 验证魔数是否匹配 */
inline bool HasValidMagic(const MessageHeader& header) {
    return std::memcmp(header.head_id, kMessageMagic, sizeof(kMessageMagic)) == 0;
}

/** 填充魔数到缓冲区 */
inline void FillMagic(char (&buffer)[4]) {
    std::memcpy(buffer, kMessageMagic, sizeof(kMessageMagic));
}

}  // namespace protocol
}  // namespace lpd

#endif  // LPD_CLIENT_PROTOCOL_H
