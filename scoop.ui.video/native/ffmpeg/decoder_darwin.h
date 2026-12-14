#include "darwin/ffmpeg_darwin.h"

#define SV_LIBRARIES                                                           \
  SV_FORMAT_LIBRARIES                                                          \
  void *scale = sv_open_dylib(SV_DYLIB(swscale, LIBSWSCALE_VERSION_MAJOR));    \
  void *resample =                                                             \
      sv_open_dylib(SV_DYLIB(swresample, LIBSWRESAMPLE_VERSION_MAJOR));

#define SV_FUNCTIONS(X)                                                        \
  X(codec, av_codec_is_decoder)                                                \
  X(codec, av_codec_iterate)                                                   \
  X(codec, av_packet_alloc)                                                    \
  X(codec, av_packet_free)                                                     \
  X(codec, av_packet_unref)                                                    \
  X(codec, avcodec_alloc_context3)                                             \
  X(codec, avcodec_flush_buffers)                                              \
  X(codec, avcodec_free_context)                                               \
  X(codec, avcodec_open2)                                                      \
  X(codec, avcodec_parameters_to_context)                                      \
  X(codec, avcodec_receive_frame)                                              \
  X(codec, avcodec_send_packet)                                                \
  X(format, av_guess_frame_rate)                                               \
  X(format, av_read_frame)                                                     \
  X(format, avformat_close_input)                                              \
  X(format, avformat_find_stream_info)                                         \
  X(format, avformat_open_input)                                               \
  X(format, avformat_seek_file)                                                \
  X(resample, swr_alloc_set_opts2)                                             \
  X(resample, swr_convert)                                                     \
  X(resample, swr_free)                                                        \
  X(resample, swr_get_delay)                                                   \
  X(resample, swr_get_out_samples)                                             \
  X(resample, swr_init)                                                        \
  X(resample, swr_set_matrix)                                                  \
  X(scale, sws_freeContext)                                                    \
  X(scale, sws_getCachedContext)                                               \
  X(scale, sws_getCoefficients)                                                \
  X(scale, sws_scale)                                                          \
  X(scale, sws_setColorspaceDetails)                                           \
  X(util, av_channel_layout_check)                                             \
  X(util, av_channel_layout_compare)                                           \
  X(util, av_channel_layout_copy)                                              \
  X(util, av_channel_layout_uninit)                                            \
  X(util, av_frame_alloc)                                                      \
  X(util, av_frame_free)                                                       \
  X(util, av_frame_unref)                                                      \
  X(util, av_free)                                                             \
  X(util, av_realloc)                                                          \
  X(util, av_rescale_q)                                                        \
  X(util, av_strerror)

SV_FFMPEG_LOADER(SV_LIBRARIES, SV_FUNCTIONS)

#define av_channel_layout_check sv_av_channel_layout_check
#define av_channel_layout_compare sv_av_channel_layout_compare
#define av_channel_layout_copy sv_av_channel_layout_copy
#define av_channel_layout_uninit sv_av_channel_layout_uninit
#define av_codec_is_decoder sv_av_codec_is_decoder
#define av_codec_iterate sv_av_codec_iterate
#define av_frame_alloc sv_av_frame_alloc
#define av_frame_free sv_av_frame_free
#define av_frame_unref sv_av_frame_unref
#define av_free sv_av_free
#define av_guess_frame_rate sv_av_guess_frame_rate
#define av_packet_alloc sv_av_packet_alloc
#define av_packet_free sv_av_packet_free
#define av_packet_unref sv_av_packet_unref
#define av_read_frame sv_av_read_frame
#define av_realloc sv_av_realloc
#define av_rescale_q sv_av_rescale_q
#define av_strerror sv_av_strerror
#define avcodec_alloc_context3 sv_avcodec_alloc_context3
#define avcodec_flush_buffers sv_avcodec_flush_buffers
#define avcodec_free_context sv_avcodec_free_context
#define avcodec_open2 sv_avcodec_open2
#define avcodec_parameters_to_context sv_avcodec_parameters_to_context
#define avcodec_receive_frame sv_avcodec_receive_frame
#define avcodec_send_packet sv_avcodec_send_packet
#define avformat_close_input sv_avformat_close_input
#define avformat_find_stream_info sv_avformat_find_stream_info
#define avformat_open_input sv_avformat_open_input
#define avformat_seek_file sv_avformat_seek_file
#define swr_alloc_set_opts2 sv_swr_alloc_set_opts2
#define swr_convert sv_swr_convert
#define swr_free sv_swr_free
#define swr_get_delay sv_swr_get_delay
#define swr_get_out_samples sv_swr_get_out_samples
#define swr_init sv_swr_init
#define swr_set_matrix sv_swr_set_matrix
#define sws_freeContext sv_sws_freeContext
#define sws_getCachedContext sv_sws_getCachedContext
#define sws_getCoefficients sv_sws_getCoefficients
#define sws_scale sv_sws_scale
#define sws_setColorspaceDetails sv_sws_setColorspaceDetails
