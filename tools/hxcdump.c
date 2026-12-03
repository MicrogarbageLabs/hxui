/* tools/hxcdump.c -- a stream's packets out of a file, for hxcbench.
 *
 *   hxcdump in.mp4 video|audio out.pkt
 *
 * Demuxes with the system's libavformat (not a pack's), and writes the
 * codec's setup and every packet of the first stream of that kind, pts in
 * microseconds, so the benchmark times decoding and nothing else.
 *
 * Format (host byte order): "HXCPKT2\n", codec name (32 bytes), kind,
 * width, height, rate, channels, block_align, bits (int32 each), extra size
 * (uint32) and bytes; then per packet: size (uint32), pts (int64), key,
 * skip_start, skip_end (uint32 each), bytes. Public domain (CC0). */
#include <libavformat/avformat.h>
#include <libavutil/intreadwrite.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: hxcdump in video|audio out.pkt\n"); return 2; }
    int video = !strcmp(argv[2], "video");
    AVFormatContext *fc = NULL;
    if (avformat_open_input(&fc, argv[1], NULL, NULL) < 0 || avformat_find_stream_info(fc, NULL) < 0) {
        fprintf(stderr, "%s: can't open\n", argv[1]);
        return 1;
    }
    int si = av_find_best_stream(fc, video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (si < 0) { fprintf(stderr, "%s: no %s stream\n", argv[1], argv[2]); return 1; }
    AVStream *st = fc->streams[si];
    AVCodecParameters *par = st->codecpar;
    FILE *o = fopen(argv[3], "wb");
    if (!o) { perror(argv[3]); return 1; }
    char name[32] = { 0 };
    snprintf(name, sizeof name, "%s", avcodec_get_name(par->codec_id));
    int32_t h[7] = { video ? 1 : 2, par->width, par->height, par->sample_rate, par->ch_layout.nb_channels,
                     par->block_align, par->bits_per_coded_sample };
    uint32_t xs = (uint32_t)par->extradata_size;
    fwrite("HXCPKT2\n", 1, 8, o);
    fwrite(name, 1, 32, o);
    fwrite(h, sizeof h, 1, o);
    fwrite(&xs, 4, 1, o);
    if (xs) fwrite(par->extradata, 1, xs, o);
    AVPacket *p = av_packet_alloc();
    long n = 0, bytes = 0;
    while (av_read_frame(fc, p) >= 0) {
        if (p->stream_index == si) {
            uint32_t sz = (uint32_t)p->size, key = !!(p->flags & AV_PKT_FLAG_KEY);
            int64_t pts = p->pts == AV_NOPTS_VALUE ? INT64_MIN : av_rescale_q(p->pts, st->time_base, (AVRational){ 1, 1000000 });
            fwrite(&sz, 4, 1, o);
            fwrite(&pts, 8, 1, o);
            fwrite(&key, 4, 1, o);
            size_t sl;
            const uint8_t *sd = av_packet_get_side_data(p, AV_PKT_DATA_SKIP_SAMPLES, &sl);
            uint32_t skip[2] = { sd && sl >= 8 ? AV_RL32(sd) : 0, sd && sl >= 8 ? AV_RL32(sd + 4) : 0 };
            fwrite(skip, 4, 2, o);
            fwrite(p->data, 1, sz, o);
            n++;
            bytes += sz;
        }
        av_packet_unref(p);
    }
    fclose(o);
    fprintf(stderr, "%s: %s %s, %ld packets, %ld bytes\n", argv[3], argv[2], name, n, bytes);
    av_packet_free(&p);
    avformat_close_input(&fc);
    return 0;
}
