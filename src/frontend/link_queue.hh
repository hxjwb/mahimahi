/* -*-mode:c++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */

#ifndef LINK_QUEUE_HH
#define LINK_QUEUE_HH

#include <queue>
#include <cstdint>
#include <string>
#include <fstream>
#include <memory>
#include <random>  // 需在文件开头添加此头文件
#include <utility>

#include "file_descriptor.hh"
#include "binned_livegraph.hh"
#include "abstract_packet_queue.hh"
class LinkQueue
{
private:
    const static unsigned int PACKET_SIZE = 1504; /* default max TUN payload size */

    unsigned int next_delivery_;
    std::vector<uint64_t> schedule_;
    uint64_t base_timestamp_;

    std::unique_ptr<AbstractPacketQueue> packet_queue_;
    QueuedPacket packet_in_transit_;
    unsigned int packet_in_transit_bytes_left_;
    std::queue<std::pair<uint64_t, std::string>> output_queue_;

    std::unique_ptr<std::ofstream> log_;
    std::unique_ptr<BinnedLiveGraph> throughput_graph_;
    std::unique_ptr<BinnedLiveGraph> delay_graph_;

    bool repeat_;
    bool finished_;



    // 丢包窗口相关成员变量
    uint64_t loss_window_start_;    // 丢包窗口开始时间（微秒
    uint64_t loss_window_duration_; // 丢包窗口持续时间（微秒）
    bool in_loss_window_;

    std::mt19937 rng_;                  // 梅森旋转算法伪随机数生成器（高效且随机性好）
    std::uniform_int_distribution<> dist_;  // 生成 [0, 99] 范围内的均匀分布整数
    double loss_ratio_ = 0.5;

    uint64_t next_delivery_time( void ) const;

    void use_a_delivery_opportunity( void );

    // 丢包
    bool is_in_loss_window(const uint64_t now);
    bool ratio_hit();  // 声明 ratio_hit() 函数
    void record_arrival( const uint64_t arrival_time, const size_t pkt_size,uint32_t ts );
    void record_drop( const uint64_t time, const size_t pkts_dropped, const size_t bytes_dropped ,uint32_t ts);
    void record_departure_opportunity( void );
    void record_departure( const uint64_t departure_time, const QueuedPacket & packet ,uint32_t ts);

    void rationalize( const uint64_t now );
    void dequeue_packet( void );

public:
    LinkQueue( const std::string & link_name, const std::string & filename, const std::string & logfile,
               const bool repeat, const bool graph_throughput, const bool graph_delay,
               std::unique_ptr<AbstractPacketQueue> && packet_queue,
               const std::string & command_line,
               const std::string & config_path );

    void read_packet( const std::string & contents );

    void write_packets( FileDescriptor & fd );

    unsigned int wait_time( void );

    bool pending_output( void ) const;

    bool finished( void ) const { return finished_; }
};

#endif /* LINK_QUEUE_HH */
