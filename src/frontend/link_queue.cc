/* -*-mode:c++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */

#include <limits>
#include <cassert>
#include <cctype>

#include "link_queue.hh"
#include "timestamp.hh"
#include "util.hh"
#include "ezio.hh"
#include "abstract_packet_queue.hh"


using namespace std;

uint64_t FIXED_DELAY_MS = 5;
uint64_t FIXED_LOSS_START = 2500;
uint64_t FIXED_LOSS_DURATION = 100;

namespace {
string trim_copy( const string & input )
{
    size_t start = 0;
    while ( start < input.size() && isspace( static_cast<unsigned char>( input[start] ) ) ) {
        start++;
    }

    size_t end = input.size();
    while ( end > start && isspace( static_cast<unsigned char>( input[end - 1] ) ) ) {
        end--;
    }

    return input.substr( start, end - start );
}

void apply_link_queue_config( const string & config_path,
                              uint64_t & delay_ms,
                              uint64_t & loss_start_ms,
                              uint64_t & loss_duration_ms,
                              double & loss_ratio )
{
    if ( config_path.empty() ) {
        return;
    }

    ifstream config_file( config_path );
    if ( not config_file.good() ) {
        throw runtime_error( string( "error opening config for reading: " ) + config_path );
    }

    string line;
    vector<string> positional_values;

    while ( config_file.good() && getline( config_file, line ) ) {
        string trimmed = trim_copy( line );
        if ( trimmed.empty() || trimmed[0] == '#' ) {
            continue;
        }

        const size_t eq_pos = trimmed.find( '=' );
        if ( eq_pos == string::npos ) {
            positional_values.push_back( trimmed );
            continue;
        }

        const string key = trim_copy( trimmed.substr( 0, eq_pos ) );
        const string value = trim_copy( trimmed.substr( eq_pos + 1 ) );

        if ( key == "delay_ms" ) {
            delay_ms = myatoi( value );
        } else if ( key == "loss_start_ms" ) {
            loss_start_ms = myatoi( value );
        } else if ( key == "loss_duration_ms" ) {
            loss_duration_ms = myatoi( value );
        } else if ( key == "loss_ratio" ) {
            loss_ratio = myatof( value );
        } else if ( key == "FIXED_DELAY_MS" ) {
            delay_ms = myatoi( value );
        } else if ( key == "FIXED_LOSS_START" ) {
            loss_start_ms = myatoi( value );
        } else if ( key == "FIXED_LOSS_DURATION" ) {
            loss_duration_ms = myatoi( value );
        }
    }

    if ( not positional_values.empty() ) {
        if ( positional_values.size() >= 1 ) {
            delay_ms = myatoi( positional_values[0] );
        }
        if ( positional_values.size() >= 2 ) {
            loss_start_ms = myatoi( positional_values[1] );
        }
        if ( positional_values.size() >= 3 ) {
            loss_duration_ms = myatoi( positional_values[2] );
        }
        if ( positional_values.size() >= 4 ) {
            loss_ratio = myatof( positional_values[3] );
        }
    }
}
} // namespace
LinkQueue::LinkQueue( const string & link_name, const string & filename, const string & logfile,
                      const bool repeat, const bool graph_throughput, const bool graph_delay,
                      unique_ptr<AbstractPacketQueue> && packet_queue,
                      const string & command_line,
                      const string & config_path )
    : next_delivery_( 0 ),
      schedule_(),
      base_timestamp_( timestamp() ),
      packet_queue_( move( packet_queue ) ),
      packet_in_transit_( "", 0 ),
      packet_in_transit_bytes_left_( 0 ),
      output_queue_(),
      log_(),
      throughput_graph_( nullptr ),
      delay_graph_( nullptr ),
      repeat_( repeat ),
      finished_( false ),
      loss_window_start_(FIXED_LOSS_START ),  // ms
      loss_window_duration_( FIXED_LOSS_DURATION ),                  // ms
      in_loss_window_( false ),
      rng_( std::random_device{}() ^ static_cast<unsigned int>(reinterpret_cast<uintptr_t>(this)) ),  // 种子 = 随机设备值 ^ 实例地址
      dist_( 0, 99 )  // 分布范围：0 到 99（共100个整数，便于按百分比控制）
      
{
    assert_not_root();

    uint64_t delay_ms = FIXED_DELAY_MS;
    uint64_t loss_start_ms = FIXED_LOSS_START;
    uint64_t loss_duration_ms = FIXED_LOSS_DURATION;
    double loss_ratio = loss_ratio_;

    apply_link_queue_config( config_path, delay_ms, loss_start_ms, loss_duration_ms, loss_ratio );

    FIXED_DELAY_MS = delay_ms;
    loss_window_start_ = loss_start_ms;
    loss_window_duration_ = loss_duration_ms;
    loss_ratio_ = loss_ratio;

    /* open filename and load schedule */
    ifstream trace_file( filename );

    if ( not trace_file.good() ) {
        throw runtime_error( filename + ": error opening for reading" );
    }

    // ifstream config_file( "/home/xiangjie/mahimahi/config.txt" );

    // if ( not config_file.good() ) {
    //     throw runtime_error( "error opening config for reading" );
    // }

    // // 第一行是延迟
    // string line;
    // getline( config_file, line );
    // FIXED_DELAY_MS = myatoi( line );

    // // 第二行是丢包窗口开始时间
    // getline( config_file, line );
    // loss_window_start_ = myatoi( line );

    // // 第三行是丢包窗口持续时间
    // getline( config_file, line );
    // loss_window_duration_ = myatoi( line );

    // //第四行是丢包率
    // getline( config_file, line );
    // loss_ratio_ = myatof( line );
    
    string line;

    while ( trace_file.good() and getline( trace_file, line ) ) {
        if ( line.empty() ) {
            throw runtime_error( filename + ": invalid empty line" );
        }

        const uint64_t ms = myatoi( line );

        if ( not schedule_.empty() ) {
            if ( ms < schedule_.back() ) {
                throw runtime_error( filename + ": timestamps must be monotonically nondecreasing" );
            }
        }

        schedule_.emplace_back( ms );
    }

    if ( schedule_.empty() ) {
        throw runtime_error( filename + ": no valid timestamps found" );
    }

    if ( schedule_.back() == 0 ) {
        throw runtime_error( filename + ": trace must last for a nonzero amount of time" );
    }

    /* open logfile if called for */
    if ( not logfile.empty() ) {
        log_.reset( new ofstream( logfile ) );
        if ( not log_->good() ) {
            throw runtime_error( logfile + ": error opening for writing" );
        }

        *log_ << "# mahimahi mm-link (" << link_name << ") [" << filename << "] > " << logfile << endl;
        *log_ << "# command line: " << command_line << endl;
        if ( not config_path.empty() ) {
            *log_ << "# link_queue config: " << config_path << endl;
        }
        *log_ << "# link_queue params: delay_ms=" << FIXED_DELAY_MS
              << " loss_start_ms=" << loss_window_start_
              << " loss_duration_ms=" << loss_window_duration_
              << " loss_ratio=" << loss_ratio_
              << endl;
        *log_ << "# queue: " << packet_queue_->to_string() << endl;
        *log_ << "# init timestamp: " << initial_timestamp() << endl;
        *log_ << "# base timestamp: " << base_timestamp_ << endl;
        const char * prefix = getenv( "MAHIMAHI_SHELL_PREFIX" );
        if ( prefix ) {
            *log_ << "# mahimahi config: " << prefix << endl;
        }
    }

    /* create graphs if called for */
    if ( graph_throughput ) {
        throughput_graph_.reset( new BinnedLiveGraph( link_name + " [" + filename + "]",
                                                      { make_tuple( 1.0, 0.0, 0.0, 0.25, true ),
                                                        make_tuple( 0.0, 0.0, 0.4, 1.0, false ),
                                                        make_tuple( 1.0, 0.0, 0.0, 0.5, false ) },
                                                      "throughput (Mbps)",
                                                      8.0 / 1000000.0,
                                                      true,
                                                      500,
                                                      [] ( int, int & x ) { x = 0; } ) );
    }

    if ( graph_delay ) {
        delay_graph_.reset( new BinnedLiveGraph( link_name + " delay [" + filename + "]",
                                                 { make_tuple( 0.0, 0.25, 0.0, 1.0, false ) },
                                                 "queueing delay (ms)",
                                                 1, false, 250,
                                                 [] ( int, int & x ) { x = -1; } ) );
    }
}

bool LinkQueue::is_in_loss_window(const uint64_t now) {
    // 若已过丢包窗口，直接返回false（避免重复判断）
    if (now > loss_window_start_ + loss_window_duration_) {
        in_loss_window_ = false;
        return false;
    }
    // 若在丢包窗口时间范围内，返回true
    in_loss_window_ = (now >= loss_window_start_);
    return in_loss_window_;
}

bool LinkQueue::ratio_hit() {
    // 生成 [0,99] 的随机整数，若 < 70 则命中丢包（70%概率）
    return dist_(rng_) < static_cast<int>(loss_ratio_ * 100);
}

void LinkQueue::record_arrival( const uint64_t arrival_time, const size_t pkt_size, uint32_t ts)
{
    /* log it */
    if ( log_ ) {
        *log_ << arrival_time << " + " << pkt_size << " " << ts << endl;
    }

    /* meter it */
    if ( throughput_graph_ ) {
        throughput_graph_->add_value_now( 1, pkt_size );
    }
}

void LinkQueue::record_drop( const uint64_t time, const size_t pkts_dropped, const size_t bytes_dropped, uint32_t ts)
{
    /* log it */
    if ( log_ ) {
        *log_ << time << " d " << pkts_dropped << " " << bytes_dropped << " " << ts << endl;
    }
}

void LinkQueue::record_departure_opportunity( void )
{
    /* log the delivery opportunity */
    if ( log_ ) {
        *log_ << next_delivery_time() << " # " << PACKET_SIZE << endl;
    }

    /* meter the delivery opportunity */
    if ( throughput_graph_ ) {
        throughput_graph_->add_value_now( 0, PACKET_SIZE );
    }    
}

void LinkQueue::record_departure( const uint64_t departure_time, const QueuedPacket & packet ,uint32_t ts)
{
    /* log the delivery */
    if ( log_ ) {
        *log_ << departure_time << " - " << packet.contents.size()
              << " " << departure_time - packet.arrival_time << " " << ts << endl;
    }

    /* meter the delivery */
    if ( throughput_graph_ ) {
        throughput_graph_->add_value_now( 2, packet.contents.size() );
    }

    if ( delay_graph_ ) {
        delay_graph_->set_max_value_now( 0, departure_time - packet.arrival_time );
    }    
}

// struct RTP_Header
// {
// 	uint32_t somehead;
// 	uint32_t timestamp;
// 	uint32_t ssrc;
// }; // total 12 bytes

// struct UDP_Header
// {
//     uint16_t src_port;
//     uint16_t dst_port;
//     uint16_t length;
//     uint16_t checksum;
// }; // total 8 bytes

// struct IP_Header
// {

//     uint8_t version_ihl;
//     uint8_t dscp_ecn;
//     uint16_t total_length;
//     uint16_t identification;
//     uint16_t flags_fragment_offset;
//     uint8_t ttl;
//     uint8_t protocol;
//     uint16_t checksum;
//     uint32_t src_ip;
//     uint32_t dst_ip;
// }; // total 20 bytes

struct Header // 0 0 8 0
{
    int bytes;
    int IP[5]; 
    int UDP[2];
    int RTP[3];

};




void LinkQueue::read_packet( const string & contents )
{


    Header *header = (Header *)contents.c_str();

    int ts = header->RTP[1];
    uint32_t tss = ntohl(ts);

    // // log
    // if ( log_ ) {
    //     *log_ << "ts " << tss << endl;
    // }

    const uint64_t now = timestamp();

    if (is_in_loss_window(now) && ratio_hit()) {
        record_drop(now, 1, contents.size(), tss);
        return;
    }

    if ( contents.size() > PACKET_SIZE ) {
        throw runtime_error( "packet size is greater than maximum" );
    }

    rationalize( now );


    record_arrival( now, contents.size(),tss );

    unsigned int bytes_before = packet_queue_->size_bytes();
    unsigned int packets_before = packet_queue_->size_packets();

    packet_queue_->enqueue( QueuedPacket( contents, now) );

    assert( packet_queue_->size_packets() <= packets_before + 1 );
    assert( packet_queue_->size_bytes() <= bytes_before + contents.size() );
    
    unsigned int missing_packets = packets_before + 1 - packet_queue_->size_packets();
    unsigned int missing_bytes = bytes_before + contents.size() - packet_queue_->size_bytes();
    
    if ( missing_packets > 0 || missing_bytes > 0 ) {
        record_drop( now, missing_packets, missing_bytes,tss );
    }
}

uint64_t LinkQueue::next_delivery_time( void ) const
{
    if ( finished_ ) {
        return -1;
    } else {
        return schedule_.at( next_delivery_ ) + base_timestamp_;
    }
}

void LinkQueue::use_a_delivery_opportunity( void )
{
    record_departure_opportunity();

    next_delivery_ = (next_delivery_ + 1) % schedule_.size();

    /* wraparound */
    if ( next_delivery_ == 0 ) {
        if ( repeat_ ) {
            base_timestamp_ += schedule_.back();
        } else {
            finished_ = true;
        }
    }
}

/* emulate the link up to the given timestamp */
/* this function should be called before enqueueing any packets and before
   calculating the wait_time until the next event */
void LinkQueue::rationalize( const uint64_t now )
{
    while ( next_delivery_time() <= now ) {
        const uint64_t this_delivery_time = next_delivery_time();

        /* burn a delivery opportunity */
        unsigned int bytes_left_in_this_delivery = PACKET_SIZE;
        use_a_delivery_opportunity();

        while ( bytes_left_in_this_delivery > 0 ) {
            if ( not packet_in_transit_bytes_left_ ) {
                if ( packet_queue_->empty() ) {
                    break;
                }
                packet_in_transit_ = packet_queue_->dequeue();
                packet_in_transit_bytes_left_ = packet_in_transit_.contents.size();
            }

            assert( packet_in_transit_.arrival_time <= this_delivery_time );
            assert( packet_in_transit_bytes_left_ <= PACKET_SIZE );
            assert( packet_in_transit_bytes_left_ > 0 );
            assert( packet_in_transit_bytes_left_ <= packet_in_transit_.contents.size() );

            /* how many bytes of the delivery opportunity can we use? */
            const unsigned int amount_to_send = min( bytes_left_in_this_delivery,
                                                     packet_in_transit_bytes_left_ );

            /* send that many bytes */
            packet_in_transit_bytes_left_ -= amount_to_send;
            bytes_left_in_this_delivery -= amount_to_send;

            /* has the packet been fully sent? */
            if ( packet_in_transit_bytes_left_ == 0 ) {
                const string content = packet_in_transit_.contents;
                Header *header = (Header *)content.c_str();
                int ts = header->RTP[1];
                uint32_t tss = ntohl(ts);

                record_departure( this_delivery_time, packet_in_transit_,tss);

                /* this packet is ready to go */
                output_queue_.push( std::make_pair( this_delivery_time + FIXED_DELAY_MS,
                                                    std::move( packet_in_transit_.contents ) ) );
            }
        }
    }
}

void LinkQueue::write_packets( FileDescriptor & fd )
{
    const uint64_t now = timestamp();
    while ( (!output_queue_.empty()) && (output_queue_.front().first <= now) ) {
        fd.write( output_queue_.front().second );
        output_queue_.pop();
    }
}

unsigned int LinkQueue::wait_time( void )
{
    const uint64_t now = timestamp();

    rationalize( now );

    // if any packet is ready to release now, don't wait
    if ( !output_queue_.empty() && output_queue_.front().first <= now ) {
        return 0;
    }

    const uint64_t ndt = next_delivery_time();
    const uint64_t next_release = output_queue_.empty() ? std::numeric_limits<uint64_t>::max()
                                                         : output_queue_.front().first;
    const uint64_t next_event = std::min( ndt, next_release );

    if ( next_event <= now ) {
        return 0;
    } else {
        return next_event - now;
    }
}

bool LinkQueue::pending_output( void ) const
{
    if ( output_queue_.empty() ) { return false; }
    return output_queue_.front().first <= timestamp();
}
