#define LOG_TAG "boot show logo"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <malloc.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <kernel/io.h>
#include <kernel/types.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <kernel/hwspinlock.h>
#include <kernel/completion.h>
#include <kernel/lib/console.h>

#include <hcuapi/common.h>
#include <hcuapi/kshm.h>
#include <hcuapi/avsync.h>
#include <hcuapi/auddec.h>
#include <hcuapi/viddec.h>
#include <hcuapi/vidmp.h>
#include <hcuapi/codec_id.h>
#include <hcuapi/dis.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/lib/libfdt/libfdt.h>
#include <hcuapi/hdmi_tx.h>
#include <hcuapi/persistentmem.h>
#include <hcuapi/sysdata.h>
#include <kernel/elog.h>
#include <hcuapi/snd.h>
#include <hcuapi/pinmux.h>
#include <hcuapi/gpio.h>
#include <hcuapi/sci.h>

typedef int (*hc_avread) (void *buf, int size, void *file);

#ifndef MKTAG
#define MKTAG(a, b, c, d)                                                      \
	((a) | ((b) << 8) | ((c) << 16) | ((unsigned)(d) << 24))
#endif

typedef struct _logoshow {
	hc_avread read;
	void *file;
	int play;
	TaskHandle_t task_id;
} logoshow;

struct completion completion = { 0 };
struct completion feed_completion = { 0 };
static logoshow *logo = NULL;
static rotate_type_e video_rotate = ROTATE_TYPE_0;
static int video_rotate_mode = 0;
static int video_mirror_mode = 0;
typedef enum flip_mode_e_{
	FLIP_MODE_NORMAL_E,
    FLIP_MODE_ROTATE_180_E,
    FLIP_MODE_H_MIRROR_E,
    FLIP_MODE_V_MIRROR_E,
}flip_mode_e;

static uint8_t showlogo_get_sys_screen_direction(int rotate,int h_flip,int v_flip)
{
	uint8_t flip_flag;
	
	if(sys_get_sysdata_flip_mode(&flip_flag)!=0)
	{
		flip_flag=0;
	}

	log_d("flip_mode = %d\n",flip_flag);
	if(rotate==0||rotate==90)
		goto hv_flip;

	if(rotate==180||rotate==270)
	{
		switch (flip_flag)
		{
			case FLIP_MODE_NORMAL_E:
				flip_flag = FLIP_MODE_ROTATE_180_E;
				break;
			case FLIP_MODE_ROTATE_180_E:
				flip_flag = FLIP_MODE_NORMAL_E;
				break;
			case FLIP_MODE_H_MIRROR_E:
				flip_flag = FLIP_MODE_V_MIRROR_E;
				break;
			case FLIP_MODE_V_MIRROR_E:
				flip_flag = FLIP_MODE_H_MIRROR_E;
				break;
			default:
				flip_flag=FLIP_MODE_ROTATE_180_E;
			break;
		}
	}

hv_flip:
	if(h_flip)
	{
		switch (flip_flag)
		{
			case FLIP_MODE_NORMAL_E:
				flip_flag = FLIP_MODE_H_MIRROR_E;
				break;
			case FLIP_MODE_ROTATE_180_E:
				flip_flag = FLIP_MODE_V_MIRROR_E;
				break;
			case FLIP_MODE_H_MIRROR_E:
				flip_flag = FLIP_MODE_NORMAL_E;
				break;
			case FLIP_MODE_V_MIRROR_E:
				flip_flag = FLIP_MODE_ROTATE_180_E;
				break;
			default:
				flip_flag=FLIP_MODE_H_MIRROR_E;
			break;
		}
	}
	else{
		if(v_flip)
		{
			switch (flip_flag)
			{
				case FLIP_MODE_NORMAL_E:
					flip_flag = FLIP_MODE_V_MIRROR_E;
					break;
				case FLIP_MODE_ROTATE_180_E:
					flip_flag = FLIP_MODE_H_MIRROR_E;
					break;
				case FLIP_MODE_H_MIRROR_E:
					flip_flag = FLIP_MODE_ROTATE_180_E;
					break;
				case FLIP_MODE_V_MIRROR_E:
					flip_flag = FLIP_MODE_NORMAL_E;
					break;
				default:
					flip_flag=FLIP_MODE_V_MIRROR_E;
				break;
			}
		}
	}
	return flip_flag;
}


void showlogo_get_rotate_by_flip_mode(flip_mode_e mode ,
                             int *p_rotate_mode ,
                             int *p_h_flip ,
                             int *p_v_flip)
{
    int rotate = 0 , h_flip = 0 , v_flip = 0;

    switch(mode)
    {
        case FLIP_MODE_ROTATE_180_E:
        {
            printf("180\n");
            rotate = ROTATE_TYPE_180;
            h_flip = 0;
            v_flip = 0;
            break;
        }

        case  FLIP_MODE_H_MIRROR_E:
        {
            printf("h_mirror\n");
            rotate = ROTATE_TYPE_0;
            h_flip = 1;
            v_flip = 0;
            break;
        }

        case FLIP_MODE_V_MIRROR_E:
        {
            // printf("v_mirror\n");
            rotate = ROTATE_TYPE_180;
            h_flip = 1;
            v_flip = 0;
            break;

        }
        case FLIP_MODE_NORMAL_E:
        {
            printf("normal\n");
            rotate = ROTATE_TYPE_0;
            h_flip = 0;
            v_flip = 0;
            break;
        }
        default:
            break;
    }

    *p_rotate_mode = rotate;
    *p_h_flip = h_flip;
    *p_v_flip = v_flip;

}



void showlogo_transfer_rotate_mode_for_screen(
                                         int init_rotate,
                                         int init_h_flip,
                                         int init_v_flip,
                                         int *p_rotate_mode ,
                                         int *p_h_flip ,
                                         int *p_v_flip ,
                                         int *p_fbdev_rotate)
{
    int fbdev_rotate[4] = { 0,270,180,90 }; //setting is anticlockwise for fvdev
    int rotate = 0 , h_flip = 0 , v_flip = 0;
    rotate = *p_rotate_mode;

    //if screen is V screen,h_flip and v_flip exchange
    if(init_rotate == 0 || init_rotate == 180)
    {
        h_flip = *p_h_flip;
        v_flip = *p_v_flip;
    }
    else
    {
        h_flip = *p_v_flip;
        v_flip = *p_h_flip;
    }

    /*setting in dts is anticlockwise */
    /*calc rotate mode*/
    if(init_rotate == 270)
    {
        rotate = (rotate + 1) & 3;
    }
    else if(init_rotate == 90)
    {
        rotate = (rotate + 3) & 3;
    }
    else if(init_rotate == 180)
    {
        rotate = (rotate + 2) & 3;
    }

    /*transfer v_flip to h_flip with rotate
    *rotate 0 + H
    *rotate 0 + V--> rotate 180 +H
    *rotate 180 + H
    *rotate 180 + V --> rotate 0  + H
    *rotate 90 + H
    *rotate 90 + V--> rotate 270 +H
    *rotate 270 +H
    *rotate 270 +V--> rotate 90 + H
    */
    if(v_flip == 1)
    {
        switch(rotate)
        {
            case ROTATE_TYPE_0:
                rotate = ROTATE_TYPE_180;
                break;
            case ROTATE_TYPE_90:
                rotate = ROTATE_TYPE_270;
                break;
            case ROTATE_TYPE_180:
                rotate = ROTATE_TYPE_0;
                break;
            case ROTATE_TYPE_270:
                rotate = ROTATE_TYPE_90;
                break;
            default:
                break;
        }
        v_flip = 0;
        h_flip = 1;
    }

    h_flip = h_flip ^ init_h_flip;

    if(p_rotate_mode != NULL)
    {
        *p_rotate_mode = rotate;
    }

    if(p_h_flip != NULL)
    {
        *p_h_flip = h_flip;
    }

    if(p_v_flip != NULL)
    {
        *p_v_flip = 0;
    }

    if(p_fbdev_rotate != NULL)
    {
        *p_fbdev_rotate = fbdev_rotate[rotate];
    }



}

int showlogo_get_flip_info(int init_rotate ,
                           int init_h_flip ,
                           int init_v_flip , 
                           int *rotate_type , 
                           int *flip_type)
{

    int rotate = 0 , h_flip = 0 , v_flip = 0;

    uint8_t flip_flag;

    if(sys_get_sysdata_flip_mode(&flip_flag) != 0)
    {
        flip_flag = 0;
    }

    showlogo_get_rotate_by_flip_mode(flip_flag ,
                            &rotate ,
                            &h_flip ,
                            &v_flip);

    showlogo_transfer_rotate_mode_for_screen(init_rotate ,
                                             init_h_flip ,
                                             init_v_flip , 
                                             &rotate ,
                                             &h_flip ,
                                             &v_flip ,
                                             NULL);

    *rotate_type = rotate;
    *flip_type = h_flip;
    return 0;
}

#ifdef CONFIG_BOOT_LCD_ROTATE
static int lcd_get_init_rotate(int init_rotate)
{
	int ret = ROTATE_TYPE_0;
	switch(init_rotate)
	{
		case 0:
			ret = ROTATE_TYPE_0;
			break;
		case 90:
			ret = ROTATE_TYPE_90;
			break;
		case 180:
			ret = ROTATE_TYPE_180;
			break;
		case 270:
			ret = ROTATE_TYPE_270;
			break;
	}
	return ret;
}
#endif

static int get_video_rotate(void)
{
	static int np = -1;
	const char *status;
	int ret = 0;
	int init_rotate = 0,init_v_flip=0,init_h_flip=0;
	uint8_t flip_mode=0;

    np = fdt_get_node_offset_by_path("/hcrtos/rotate");
    if(np < 0){
        log_w("%s:%d: fdt_get_node_offset_by_path failed\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_string_index(np, "status", 0, &status);
    if(ret != 0){
        log_w("%s:%d: fdt_get_property_u_32_index ir_key failed\n", __func__, __LINE__);
    }

    if(strcmp(status, "okay")){
        log_w("%s:%d: rotate is disable\n", __func__, __LINE__);
        return -1;
    }

    ret = fdt_get_property_u_32_index(np, "rotate", 0, &init_rotate);
    if(ret != 0){
        log_w("%s:%d: fdt_get_property_u_32_index ir_key failed\n", __func__, __LINE__);
    }

	ret = fdt_get_property_u_32_index(np, "h_flip", 0, &init_h_flip);
	if(ret != 0){
        log_w("%s:%d: fdt_get_property_u_32_index init-h_flip failed\n", __func__, __LINE__);
    }

	ret = fdt_get_property_u_32_index(np, "v_flip", 0, &init_v_flip);
	if(ret != 0){
        log_w("%s:%d: fdt_get_property_u_32_index init-v_flip failed\n", __func__, __LINE__);
    }
#ifdef CONFIG_BOOT_LCD_ROTATE
    video_rotate_mode = lcd_get_init_rotate(init_rotate);
#else
    showlogo_get_flip_info(init_rotate, init_h_flip, init_v_flip,&video_rotate_mode ,&video_mirror_mode);
#endif
    video_rotate = video_rotate_mode;

	
    log_d("%s:%d: video_rotate=%d video_rotate_mode=%d video_mirror_mode %d init_rotate %d flip_mode %d\n", __func__, __LINE__,
            video_rotate, video_rotate_mode,video_mirror_mode,init_rotate,flip_mode);

    return 0;
}

#ifdef CONFIG_BOOT_HDMI_TX_CHECK_EDID
static int tvsys_to_tvtype(enum TVSYS tv_sys, struct dis_tvsys *tvsys)
{
    switch(tv_sys){
        case TVSYS_480I:
            tvsys->tvtype = TV_NTSC;
            tvsys->progressive = 0;
        break;

        case TVSYS_480P:
            tvsys->tvtype = TV_NTSC;
            tvsys->progressive = 1;
        break;

        case TVSYS_576I :
            tvsys->tvtype = TV_PAL;
            tvsys->progressive = 0;
        break;

        case TVSYS_576P:
            tvsys->tvtype = TV_PAL;
            tvsys->progressive = 1;
        break;

        case TVSYS_720P_50:
            tvsys->tvtype = TV_LINE_720_30;
            tvsys->progressive = 1;
        break;

        case TVSYS_720P_60:
            tvsys->tvtype = TV_LINE_720_30;
            tvsys->progressive = 1;
        break;

        case TVSYS_1080I_25:
            tvsys->tvtype = TV_LINE_1080_25;
            tvsys->progressive = 0;
        break;

        case TVSYS_1080I_30:
            tvsys->tvtype = TV_LINE_1080_30;
            tvsys->progressive = 0;
        break;

        case TVSYS_1080P_24:
            tvsys->tvtype = TV_LINE_1080_24;
            tvsys->progressive = 1;
        break;

        case TVSYS_1080P_25:
            tvsys->tvtype = TV_LINE_1080_25;
            tvsys->progressive = 1;
        break;

        case TVSYS_1080P_30:
            tvsys->tvtype = TV_LINE_1080_30;
            tvsys->progressive = 1;
        break;

        case TVSYS_1080P_50:
            tvsys->tvtype = TV_LINE_1080_50;
            tvsys->progressive = 1;
        break;

        case TVSYS_1080P_60:
            tvsys->tvtype = TV_LINE_1080_60;
            tvsys->progressive = 1;
        break;

        case TVSYS_3840X2160P_30:
            tvsys->tvtype = TV_LINE_3840X2160_30;
            tvsys->progressive = 1;
        break;

        case TVSYS_4096X2160P_30:
            //tvsys->tvtype = TV_LINE_4096X2160_30;
            tvsys->tvtype = TV_LINE_3840X2160_30;
            tvsys->progressive = 1;
        break;

        default:
            tvsys->tvtype = TV_LINE_720_30;
            tvsys->progressive = 1;
    }

    //printf("%s:%d: tvtype=%d\n", __func__, __LINE__, tvsys->tvtype);
    //printf("%s:%d: progressive=%d\n", __func__, __LINE__, tvsys->progressive);

    return 0;
}

static int hdmi_tx_save_tvtype(tvtype_e tvtype)
{
	int fd;
	struct persistentmem_node node;
	struct sysdata sysdata = { 0 };

	fd = open("/dev/persistentmem", O_SYNC | O_RDWR);
	if (fd < 0) {
		printf("open /dev/persistentmem failed\n");
		return -1;
	}

	sysdata.tvtype = tvtype;
	node.id = PERSISTENTMEM_NODE_ID_SYSDATA;
	node.offset = offsetof(struct sysdata, tvtype);
	node.size = sizeof(sysdata.tvtype);
	node.buf = &sysdata.tvtype;

	if (ioctl(fd, PERSISTENTMEM_IOCTL_NODE_PUT, &node) < 0) {
		printf("put sysdata failed\n");
		close(fd);
		return -1;
	}

	close(fd);

    return 0;
}

/* only get edid and set tvtype */
static int hdmi_tx_edid_detect(void)
{
    int tx_fd = -1;
    int dis_fd = -1;
    int ret = 0;
    enum TVSYS tv_sys = 0;
    struct dis_tvsys out_tvsys = {0};
    enum TVTYPE cur_tvtype = 0;
    bool cur_progressive = 0;
    int timeout = 10;

    tx_fd = open("/dev/hdmi" , O_RDONLY);
    if(tx_fd < 0){
        printf("open /dev/hdmi_tx failed, tx_fd=%d\n", tx_fd);
        goto err;
    }

    dis_fd = open("/dev/dis" , O_RDWR);
    if(dis_fd < 0){
        printf("open /dev/dis failed, dis_fd=%d\n", dis_fd);
        goto err;
    }

    /* get default tvsys */
    out_tvsys.distype = DIS_TYPE_HD;
    out_tvsys.layer = DIS_LAYER_MAIN;

    ret = ioctl(dis_fd , DIS_GET_TVSYS , &out_tvsys);
    if(ret < 0){
        printf("DIS_SET_TVSYS failed, ret=%d\n", ret);
        goto err;
    }

    cur_tvtype = out_tvsys.tvtype;
    cur_progressive = out_tvsys.progressive;

#if 0
    printf("%s:%d: distype=%d\n", __func__, __LINE__, out_tvsys.distype);
    printf("%s:%d: layer=%d\n", __func__, __LINE__, out_tvsys.layer);
    printf("%s:%d: tvtype=%d\n", __func__, __LINE__, out_tvsys.tvtype);
    printf("%s:%d: progressive=%d\n", __func__, __LINE__, out_tvsys.progressive);
#endif

    /* get edid */
    while(timeout--){
        ret = ioctl(tx_fd, HDMI_TX_GET_EDID_TVSYS, &tv_sys);
        if(ret == 0){
            printf("%s:%d: tv_sys=%d, timeout=%d\n", __func__, __LINE__, tv_sys, timeout);
            break;
        }

        usleep(10*1000);
    }

    if(timeout <= 0){
        printf("%s:%d: warning: HDMI_TX_GET_EDID_TVSYS failed\n", __func__, __LINE__);
        goto err;
    }

    tvsys_to_tvtype(tv_sys, &out_tvsys);
    if(cur_tvtype != out_tvsys.tvtype || cur_progressive != out_tvsys.progressive){
        /* set tvtype */
        out_tvsys.distype = DIS_TYPE_HD;
        out_tvsys.layer = DIS_LAYER_MAIN;

        printf("%s:%d: set tvtype to %d\n", __func__, __LINE__, out_tvsys.tvtype);
        ret = ioctl(dis_fd , DIS_SET_TVSYS , &out_tvsys);
        if(ret < 0){
            printf("DIS_SET_TVSYS failed, ret=%d\n", ret);
            goto err;
        }

        hdmi_tx_save_tvtype(out_tvsys.tvtype);
    }

    close(tx_fd);
    close(dis_fd);

    return 0;

err:
    if(tx_fd >= 0){
        close(tx_fd);
        tx_fd = -1;
    }

    if(dis_fd >= 0){
        close(dis_fd);
        dis_fd = -1;
    }

    return ret;
}
#endif

static int block_write(int fd, void *data, int size, int *play)
{
	if (fd < 0) {
		return -1;
	}

	do {
		if (write(fd, data, size) != size) {
			usleep(10 * 1000);
		} else {
			return 0;
		}
	} while (*play);

	return -1;
}

static void write_eos_packet(int fd, int *play)
{
	AvPktHd pkthd = { 0 };

	//write header only
	pkthd.pts = 0;
	pkthd.size = 0;
	pkthd.flag = AV_PACKET_EOS;
	block_write(fd, &pkthd, sizeof(AvPktHd), play);
}

static void api_set_i2so_gpio_mute(bool val)//1 mute 0 no mute
{
	int snd_fd = -1;
	snd_fd = open("/dev/sndC0i2so", O_WRONLY);
	if (snd_fd < 0) {
		printf ("open snd_fd %d failed\n", snd_fd);
		return;
	}
	ioctl(snd_fd, SND_IOCTL_SET_MUTE, val);
	close(snd_fd);
}

static void showlogo_vf320_audio_pinmux_init(void)
{
#if defined(CONFIG_SOC_HC16XX)
	int ret = 0;

	/* TRUE golden DTB selects L05 function 3 (SPDIF). Preserve that route
	 * towards the companion/DAC; the analog amp is downstream. Exact board
	 * wiring and this custom SPODMA chime still require audible validation. */
	ret |= pinmux_configure(PINPAD_L05, PINMUX_L05_SPDIF);
	printf("VF320 pcm logo: spdif pinmux ret=%d\n", ret);
#endif
}

/* Consume a complete checksummed AC69 success ACK. The UART is nonblocking;
 * a header alone or a successful write does not prove command acceptance. */
static volatile int s_chime_cancel = 0;

static int showlogo_vf320_bt_ack(int fd)
{
	unsigned char frame[32];
	unsigned int used = 0, length = 0;
	int poll;

	for (poll = 0; poll < 22; poll++) {
		unsigned char byte;
		int bytes;
		for (bytes = 0; bytes < 128 && read(fd, &byte, 1) == 1; bytes++) {
			if (used == 0 && byte != 0xac)
				continue;
			if (used == 1 && byte != 0x69) {
				used = byte == 0xac ? 1 : 0;
				continue;
			}
			frame[used++] = byte;
			if (used == 4) {
				length = frame[2] | ((unsigned int)frame[3] << 8);
				if (length < 9 || length > sizeof(frame))
					used = 0;
			}
			if (used >= 9 && used == length) {
				unsigned int sum = 0, i;
				for (i = 0; i < length - 2; i++)
					sum += frame[i];
				if ((sum & 0xffff) ==
				    (frame[length - 2] | ((unsigned int)frame[length - 1] << 8)) &&
				    frame[5] == 0 && frame[6] + 9U == length &&
				    (frame[6] == 0 || frame[7] == 0))
					return 0;	/* live AC6955F ACK: ac 69 09 00 00 00 00 1e 01 */
				used = 0;
			}
		}
		if (poll < 21)
			usleep(20 * 1000);
	}
	return -1;
}

static int showlogo_vf320_bt_send(int fd, unsigned char cmd, unsigned char value)
{
	unsigned char frame[10] = { 0xac, 0x69, 10, 0, 0, cmd, 1, value, 0, 0 };
	unsigned int sum = 0;
	int i;

	for (i = 0; i < 8; i++)
		sum += frame[i];
	frame[8] = sum & 0xff;
	frame[9] = sum >> 8;
	if (write(fd, frame, sizeof(frame)) != sizeof(frame))
		return -1;
	return showlogo_vf320_bt_ack(fd);
}

/* TRUE golden main 8001e858/8001cbb4: C7=1 (mute), T05=1, 1ms, C7=0.
 * Keep the existing digital input setup, but do not leave C7 asserted or
 * treat the chip-alive header as acknowledgement of all later commands. */
static int showlogo_vf320_amp_bringup(void)
{
	static const unsigned char poweron[9] = {
		0xAC, 0x69, 0x09, 0x00, 0x00, 0x02, 0x00, 0x20, 0x01
	};
	static const unsigned char bringup[][2] = {
		{ 0xc8, 1 }, { 0x11, 1 }, { 0x4a, 7 },
		{ 0xc6, 1 },
	};
	struct sci_setting set;
	unsigned char rx[32];
	int fd, i, n, alive = 0, ret = -1;

	/* O_NONBLOCK: a blocking read() here hangs the chime task forever if the
	 * chip never answers (v5 regression — no chime, no log line). */
	fd = open("/dev/uart1", O_RDWR | O_NONBLOCK);
	if (fd < 0)
		return -1;
	set.bits_mode = bits_mode_default;
	set.parity_mode = PARITY_NONE;
	ioctl(fd, SCIIOC_SET_BAUD_RATE_115200, NULL);
	ioctl(fd, SCIIOC_SET_SETTING, &set);
	usleep(20000);

	/* chip-alive handshake: up to 4s (20 x 200ms), non-blocking RX drain */
	for (i = 0; i < 20 && !alive && !s_chime_cancel; i++) {
		int drain;
		write(fd, poweron, sizeof(poweron));
		usleep(200 * 1000);
		for (drain = 0; drain < 4 && !alive &&
		     (n = read(fd, rx, sizeof(rx))) > 0; drain++) {
			int k;
			for (k = 0; k + 1 < n; k++)
				if (rx[k] == 0xAC && rx[k + 1] == 0x69)
					alive = 1;
		}
	}
	printf("VF320 pcm logo: AC6955F %s after %dms\n",
	       alive ? "alive" : "NO RX", i * 200);
	if (!alive || s_chime_cancel)
		goto out;
	/* Finish draining the power-on response before issuing a new command. */
	for (n = 0; n < 4; n++)
		if (read(fd, rx, sizeof(rx)) <= 0)
			break;
	if (showlogo_vf320_bt_send(fd, 0xc7, 1) < 0)
		goto out;

	for (i = 0; i < (int)(sizeof(bringup) / sizeof(bringup[0])); i++) {
		if (s_chime_cancel || showlogo_vf320_bt_send(fd, bringup[i][0], bringup[i][1]) < 0) {
			printf("VF320 pcm logo: AC6955F command %02x ACK timeout\n", bringup[i][0]);
			goto out;
		}
	}
	gpio_configure(PINPAD_T05, GPIO_DIR_OUTPUT);
	gpio_set_output(PINPAD_T05, 1);
	usleep(1000);
	ret = showlogo_vf320_bt_send(fd, 0xc7, 0);
	usleep(100 * 1000);   /* amp ramp */
out:
	if (ret < 0)
		printf("VF320 pcm logo: amp bring-up not acknowledged\n");
	close(fd);
	return ret;
}

/* VF320 bounded boot chime: mixer gain is not a PCM limiter. The SPO mirror
 * can tap ahead of gain, so every sample is scaled before entering DMA. */
enum {
	VF320_CHIME_RATE = 48000,
	VF320_CHIME_FRAME_BYTES = 4,
	VF320_CHIME_PERIOD_FRAMES = 256,
	VF320_CHIME_PERIODS = 4,
	VF320_CHIME_MAX_FRAMES = 4 * VF320_CHIME_RATE,
	VF320_CHIME_FADE_FRAMES = 480,
	/* 2026-11-17: quieter still. Default -8 dB (2300 -> 916); a level from
	 * VFBOOT:/vf320.chime (written by Linux luxvol) follows the system volume, never above
	 * the previous 2300 (4096 was too loud: 40-50 % less). */
	VF320_CHIME_PEAK_DEFAULT = 916,
	VF320_CHIME_PEAK_MAX = 2300,
	VF320_CHIME_INPUT_THRESHOLD = 64,
	VF320_CHIME_SCAN_FRAMES = 5 * VF320_CHIME_RATE,
	/* Calibration by ear, 2026-11-16, on the same I2SO->SPO path (Linux,
	 * full hardware gain): sine peak 128 inaudible/very quiet, 2048 moderate,
	 * 17000 painfully loud. The clip is normalised to s_chime_peak (below). */
	VF320_CHIME_VOLUME = 100,
};

/* Chime peak per luxvol level (luxmips/src/luxvol/luxvol.h: 0 silent, 1..25 = -66..0 dB in
 * 2.75 dB steps, 26..30 boost). Anchored at luxvol's default level 16 = the new default 916:
 * peak[L] = 916 * 10^((dB[L] - dB[16]) / 20), capped at VF320_CHIME_PEAK_MAX. Host-computed:
 * the 74Kc has no FPU. */
static const uint16_t vf320_chime_level_peak[31] = {
	0, 8, 11, 15, 21, 28, 39, 53, 73, 100, 139, 189, 258, 356, 492, 671,
	916, 1264, 1745, 2300, 2300, 2300, 2300, 2300, 2300, 2300, 2300, 2300, 2300, 2300, 2300,
};
static int s_chime_peak = VF320_CHIME_PEAK_DEFAULT;

/* Read VFBOOT:/vf320.chime from the stick: "mute", or a luxvol level 0..30 (optionally
 * followed by more text). Returns the peak to use, 0 = no chime. Missing or malformed file:
 * the default. Called on the caller's task before a chime starts: the stick is mounted by
 * then (the Linux-path chime starts after the USB scan found the stick; the HCRTOS path
 * runs after that scan; the update-done chime runs from the stick's mount notifier). */
static int showlogo_chime_choose_peak(void)
{
	static const char *const media[] = {
		"sda1", "sda2", "sda3", "sda4", "sdb1", "sdb2", "sdc1", "sdc2",
		"mmcblk0p1", "mmcblk0p2",
	};
	char path[48], line[16];
	unsigned i;

	for (i = 0; i < sizeof(media) / sizeof(media[0]); i++) {
		struct stat sb;
		FILE *fp;
		size_t n;
		long level;
		char *end;

		snprintf(path, sizeof(path), "/media/%s/vf320.chime", media[i]);
		if (stat(path, &sb) || !S_ISREG(sb.st_mode) || sb.st_size <= 0 || sb.st_size > 64)
			continue;
		fp = fopen(path, "r");
		if (!fp)
			continue;
		n = fread(line, 1, sizeof(line) - 1, fp);
		fclose(fp);
		line[n] = 0;
		if (!strncmp(line, "mute", 4)) {
			printf("VF320 pcm logo: %s says mute -> no chime\n", path);
			return 0;
		}
		level = strtol(line, &end, 10);
		if (end == line || level < 0 || level > 30 ||
		    (*end && *end != '\n' && *end != '\r' && *end != ' ')) {
			printf("VF320 pcm logo: %s malformed -> default peak %d\n", path,
			       VF320_CHIME_PEAK_DEFAULT);
			return VF320_CHIME_PEAK_DEFAULT;
		}
		printf("VF320 pcm logo: %s level %ld -> peak %d\n", path, level,
		       vf320_chime_level_peak[level]);
		return vf320_chime_level_peak[level];
	}
	return VF320_CHIME_PEAK_DEFAULT;
}

/* Find audible content within a bounded input prefix, then measure the exact
 * <=1s window before touching the audio hardware. The installed legacy clip
 * starts with ~0.9s of silence; blindly capping its first second erased it. */
static int showlogo_chime_window(FILE *fp, uint8_t *buf, int available,
				int *total, int *peak)
{
	int offset = 0, start = -1, limit = available;

	if (limit > VF320_CHIME_SCAN_FRAMES)
		limit = VF320_CHIME_SCAN_FRAMES;
	while (offset < limit && start < 0 && !s_chime_cancel) {
		int frames = limit - offset, frame;
		if (frames > VF320_CHIME_PERIOD_FRAMES)
			frames = VF320_CHIME_PERIOD_FRAMES;
		if (fread(buf, 1, frames * VF320_CHIME_FRAME_BYTES, fp) !=
		    (size_t)frames * VF320_CHIME_FRAME_BYTES || ferror(fp))
			return -1;
		for (frame = 0; frame < frames && start < 0; frame++) {
			int channel;
			for (channel = 0; channel < 2; channel++) {
				int index = frame * VF320_CHIME_FRAME_BYTES + channel * 2;
				int sample = (int16_t)((unsigned)buf[index] | ((unsigned)buf[index + 1] << 8));
				if (sample >= VF320_CHIME_INPUT_THRESHOLD || sample <= -VF320_CHIME_INPUT_THRESHOLD)
					start = offset + frame;
			}
		}
		offset += frames;
	}
	if (s_chime_cancel)
		return -1;
	if (start < 0)
		return 1; /* No useful content: leave the audio hardware untouched. */
	*total = available - start;
	if (*total > VF320_CHIME_MAX_FRAMES)
		*total = VF320_CHIME_MAX_FRAMES;
	if (fseek(fp, start * VF320_CHIME_FRAME_BYTES, SEEK_SET) != 0)
		return -1;
	*peak = 0;
	for (offset = 0; offset < *total && !s_chime_cancel;) {
		int frames = *total - offset, index;
		if (frames > VF320_CHIME_PERIOD_FRAMES)
			frames = VF320_CHIME_PERIOD_FRAMES;
		if (fread(buf, 1, frames * VF320_CHIME_FRAME_BYTES, fp) !=
		    (size_t)frames * VF320_CHIME_FRAME_BYTES || ferror(fp))
			return -1;
		for (index = 0; index < frames * VF320_CHIME_FRAME_BYTES; index += 2) {
			int sample = (int16_t)((unsigned)buf[index] | ((unsigned)buf[index + 1] << 8));
			if (sample < 0)
				sample = -sample;
			if (sample > *peak)
				*peak = sample;
		}
		offset += frames;
	}
	if (s_chime_cancel || !*peak || fseek(fp, start * VF320_CHIME_FRAME_BYTES, SEEK_SET) != 0)
		return -1;
	return 0;
}

/* 2026-11-17 v5: smooth fade-out on request (hand-off): smoothstep gain over VF320_CHIME_FO
 * frames from the position where the request was seen; the clip then ends there. */
#define VF320_CHIME_FO	(48 * 280)	/* 280 ms */
static volatile int s_chime_fade_req = 0;
static volatile int s_chime_played = 0;
static int s_chime_fo_start = -1;

static void showlogo_chime_scale_pcm(uint8_t *buf, int frames, int offset, int total, int peak)
{
	int frame, channel;

	for (frame = 0; frame < frames; frame++) {
		int position = offset + frame;
		int fade = VF320_CHIME_FADE_FRAMES;
		if (position < fade)
			fade = position;
		if (total - 1 - position < fade)
			fade = total - 1 - position;
		for (channel = 0; channel < 2; channel++) {
			int index = frame * VF320_CHIME_FRAME_BYTES + channel * 2;
			int sample = (int16_t)((unsigned)buf[index] | ((unsigned)buf[index + 1] << 8));
			sample = sample * s_chime_peak / peak;
			/* The source is scanned first, but clamp also covers a file changed
			 * between passes; no source sample can exceed the digital limit. */
			if (sample > s_chime_peak)
				sample = s_chime_peak;
			if (sample < -s_chime_peak)
				sample = -s_chime_peak;
			if (s_chime_fo_start >= 0 && position >= s_chime_fo_start) {
				int r = (s_chime_fo_start + VF320_CHIME_FO - position) * 4096 / VF320_CHIME_FO;
				int g;
				if (r < 0)
					r = 0;
				if (r > 4096)
					r = 4096;
				g = (r * r >> 12) * (3 * 4096 - 2 * r) >> 12;	/* smoothstep, Q12 */
				sample = sample * g >> 12;
			}
			sample = sample * fade / VF320_CHIME_FADE_FRAMES;
			buf[index] = (uint16_t)sample & 0xff;
			buf[index + 1] = (uint16_t)sample >> 8;
		}
	}
}

static int showlogo_chime_mute_amp(void)
{
	int fd = open("/dev/uart1", O_RDWR | O_NONBLOCK);
	int ret;

	if (fd < 0)
		return -1;
	ret = showlogo_vf320_bt_send(fd, 0xc7, 1);
	close(fd);
	return ret;
}

static int showlogo_play_pcm_chime(const char *path)
{
#if defined(CONFIG_SOUND)
	struct snd_pcm_params params = { 0 };
	struct snd_hw_info hw = { 0 };
	snd_pcm_uframes_t poll_size = VF320_CHIME_PERIOD_FRAMES;
	FILE *fp = NULL;
	uint8_t *buf = NULL;
	uint8_t volume = VF320_CHIME_VOLUME, old_volume = 0;
	int fd = -1, spo_fd = -1, ret = -1;
	int volume_saved = 0, i2so_configured = 0, spo_configured = 0;
	int amp_touched = 0, stopped = 1, total, peak = 0, played = 0;
	int window;
	unsigned int wait_us;
	long length;

	if (!path || s_chime_cancel)
		return -1;
	s_chime_fade_req = 0;
	s_chime_played = 0;
	s_chime_fo_start = -1;
	fp = fopen(path, "rb");
	if (!fp || fseek(fp, 0, SEEK_END) != 0)
		goto out;
	length = ftell(fp);
	if (length <= 0 || length % VF320_CHIME_FRAME_BYTES || fseek(fp, 0, SEEK_SET) != 0)
		goto out;
	buf = malloc(VF320_CHIME_PERIOD_FRAMES * VF320_CHIME_FRAME_BYTES);
	if (!buf)
		goto out;
	window = showlogo_chime_window(fp, buf, length / VF320_CHIME_FRAME_BYTES, &total, &peak);
	if (window != 0) {
		if (window > 0)
			ret = 0;
		goto out;
	}
	wait_us = (unsigned int)(total * 1000000ULL / VF320_CHIME_RATE) + 100000;
	fd = open("/dev/sndC0i2so", O_WRONLY);
	spo_fd = open("/dev/sndC0spo", O_WRONLY);
	if (fd < 0 || spo_fd < 0) {
		printf("VF320 pcm logo: I2SO/SPO unavailable, skipping chime\n");
		goto out;
	}
	if (ioctl(fd, SND_IOCTL_GET_VOLUME, &old_volume) < 0 || old_volume > 100)
		goto out;
	volume_saved = 1;
	if (ioctl(fd, SND_IOCTL_SET_MUTE, 1) < 0 ||
	    ioctl(fd, SND_IOCTL_SET_VOLUME, &volume) < 0)
		goto out;

	/* Reuse the audibly demonstrated HCRTOS I2SO -> SPO mirror path. The
	 * linked driver counts period_size in frames, despite the old header. */
	params.access = SND_PCM_ACCESS_RW_INTERLEAVED;
	params.format = SND_PCM_FORMAT_S16_LE;
	params.sync_mode = AVSYNC_TYPE_FREERUN;
	params.align = SND_PCM_ALIGN_LEFT;
	params.rate = VF320_CHIME_RATE;
	params.channels = 2;
	params.bitdepth = 16;
	params.period_size = VF320_CHIME_PERIOD_FRAMES;
	params.periods = VF320_CHIME_PERIODS;
	params.start_threshold = 2;
	params.pcm_source = SND_SPO_SOURCE_I2SODMA;
	spo_configured = 1;
	if (ioctl(spo_fd, SND_IOCTL_HW_PARAMS, &params) < 0)
		goto out;
	params.pcm_source = SND_PCM_SOURCE_AUDPAD;
	i2so_configured = 1;
	if (ioctl(fd, SND_IOCTL_HW_PARAMS, &params) < 0 ||
	    ioctl(fd, SND_IOCTL_GET_HW_INFO, &hw) < 0 ||
	    hw.dma_size != VF320_CHIME_PERIOD_FRAMES * VF320_CHIME_PERIODS * VF320_CHIME_FRAME_BYTES ||
	    ioctl(fd, SND_IOCTL_AVAIL_MIN, &poll_size) < 0)
		goto out;
	showlogo_vf320_audio_pinmux_init();
	if (s_chime_cancel || ioctl(spo_fd, SND_IOCTL_START, 0) < 0 ||
	    ioctl(fd, SND_IOCTL_START, 0) < 0 ||
	    ioctl(fd, SND_IOCTL_SET_MUTE, 0) < 0)
		goto out;
	/* No samples have entered DMA yet. Bring-up mutes C7 before changing
	 * companion input mode and enabling T05, then checks the unmute ACK. */
	amp_touched = 1;
	if (showlogo_vf320_amp_bringup() < 0 || s_chime_cancel)
		goto out;

	while (played < total && !s_chime_cancel) {
		struct snd_xfer xfer = { 0 };
		int frames;
		size_t got;

		if (s_chime_fade_req && s_chime_fo_start < 0) {
			s_chime_fo_start = played;
			if (played + VF320_CHIME_FO < total)
				total = played + VF320_CHIME_FO;
		}
		frames = total - played;

		if (frames > VF320_CHIME_PERIOD_FRAMES)
			frames = VF320_CHIME_PERIOD_FRAMES;
		got = fread(buf, 1, frames * VF320_CHIME_FRAME_BYTES, fp);
		if (ferror(fp) || got != (size_t)frames * VF320_CHIME_FRAME_BYTES)
			goto out;
		showlogo_chime_scale_pcm(buf, frames, played, total, peak);
		xfer.data = buf;
		xfer.frames = frames;
		while (ioctl(fd, SND_IOCTL_XFER, &xfer) < 0) {
			if (s_chime_cancel || wait_us < 5000)
				goto out;
			usleep(5000);
			wait_us -= 5000;
		}
		played += frames;
		s_chime_played = played;
	}
	if (s_chime_cancel)
		goto out;
	/* 4096 bytes hold 21.33ms; drain only that tail, not the whole clip again. */
	usleep(30000);
	ret = 0;
out:
	if (amp_touched && showlogo_chime_mute_amp() < 0)
		ret = -1;
	if (volume_saved && ioctl(fd, SND_IOCTL_SET_MUTE, 1) < 0)
		ret = -1;
	if (i2so_configured && ioctl(fd, SND_IOCTL_DROP, 0) < 0) {
		stopped = 0;
		ret = -1;
	}
	if (spo_configured && ioctl(spo_fd, SND_IOCTL_DROP, 0) < 0) {
		stopped = 0;
		ret = -1;
	}
	if (volume_saved && stopped && ioctl(fd, SND_IOCTL_SET_VOLUME, &old_volume) < 0)
		ret = -1;
	if (i2so_configured && ioctl(fd, SND_IOCTL_HW_FREE, 0) < 0)
		ret = -1;
	if (spo_configured && ioctl(spo_fd, SND_IOCTL_HW_FREE, 0) < 0)
		ret = -1;
	if (fd >= 0)
		close(fd);
	if (spo_fd >= 0)
		close(spo_fd);
	free(buf);
	if (fp)
		fclose(fp);
	printf("VF320 pcm logo: result=%d frames=%d peak<=%d mixer=%u\n",
	       ret, played, s_chime_peak, volume);
	return ret;
#else
	(void)path;
	return -1;
#endif
}

static volatile int s_chime_active = 0;

static void showlogo_pcm_chime_task(void *arg)
{
	const char *path = (const char *)arg;

	showlogo_play_pcm_chime(path);
	s_chime_active = 0;
	vTaskDelete(NULL);
}

static void showlogo_start_pcm_chime(const char *path)
{
#if defined(CONFIG_SOUND)
	BaseType_t ret;

	if (!path || s_chime_active)
		return;
	s_chime_peak = showlogo_chime_choose_peak();
	if (!s_chime_peak)
		return;
	taskENTER_CRITICAL();
	if (s_chime_active) {
		taskEXIT_CRITICAL();
		return;
	}
	s_chime_cancel = 0;
	s_chime_active = 1;
	taskEXIT_CRITICAL();
	ret = xTaskCreate(showlogo_pcm_chime_task, "logo_pcm", 0x2000,
			  (void *)path, portPRI_TASK_NORMAL, NULL);
	if (ret != pdPASS) {
		printf("VF320 pcm logo: task create failed\n");
		showlogo_play_pcm_chime(path);
		s_chime_active = 0;
	}
#else
	(void)path;
#endif
}

/* VF320: fire the chime on its background task (used at the pre-OS handoff) */
void showlogo_chime_async(const char *path)
{
	showlogo_start_pcm_chime(path);
}

/* VF320 fast boot (2026-11-17): read VFBOOT:/vf320.chime now, on the caller's task (the one
 * that owns the stick), and remember the decision for showlogo_chime_async_prepared(). */
static int s_chime_prepared = -1;
int showlogo_chime_prepare(void)
{
	s_chime_prepared = showlogo_chime_choose_peak();
	return s_chime_prepared;
}

static void (*s_chime_pre)(void);
static const char *s_chime_pre_path;

static void showlogo_chime_pre_task(void *arg)
{
	(void)arg;
	if (s_chime_pre)
		s_chime_pre();		/* e.g. the AC6955F backlight frames: same UART, so serial */
	if (s_chime_peak && !s_chime_cancel)
		showlogo_play_pcm_chime(s_chime_pre_path);
	s_chime_active = 0;
	vTaskDelete(NULL);
}

/* Run pre() and then the prepared chime on one side task, so neither delays the caller.
 * showlogo_shutdown_*() waits for (and cancels) it like any chime. */
void showlogo_chime_async_prepared(const char *path, void (*pre)(void))
{
#if defined(CONFIG_SOUND)
	taskENTER_CRITICAL();
	if (s_chime_active) {
		taskEXIT_CRITICAL();
		return;
	}
	s_chime_cancel = 0;
	s_chime_active = 1;
	taskEXIT_CRITICAL();
	s_chime_peak = s_chime_prepared >= 0 ? s_chime_prepared : VF320_CHIME_PEAK_DEFAULT;
	s_chime_pre = pre;
	s_chime_pre_path = path;
	if (xTaskCreate(showlogo_chime_pre_task, "logo_pcm", 0x2000, NULL,
			portPRI_TASK_NORMAL, NULL) != pdPASS) {
		if (pre)
			pre();
		s_chime_active = 0;
	}
#else
	if (pre)
		pre();
	(void)path;
#endif
}

/* Hand-off: let a playing chime reach min_ms (waiting at most max_wait_ms; the caller keeps the
 * logo animating meanwhile), then ask for the smooth fade-out. Returns at once when muted. */
void showlogo_chime_fade_out(int min_ms, int max_wait_ms)
{
	if (!s_chime_active)
		return;
	while (s_chime_active && s_chime_played < min_ms * (VF320_CHIME_RATE / 1000) && max_wait_ms > 0) {
		usleep(10000);
		max_wait_ms -= 10;
	}
	s_chime_fade_req = 1;
	printf("VF320 pcm logo: fade-out requested after %d ms\n", s_chime_played / (VF320_CHIME_RATE / 1000));
}

/* Wait (without cancelling) until a running chime has finished, at most max_ms. */
void showlogo_chime_wait(int max_ms)
{
	while (s_chime_active && max_ms > 0) {
		usleep(10000);
		max_ms -= 10;
	}
}

/* VF320: play the chime synchronously (upgrade-done etc.) */
void showlogo_chime_blocking(const char *path)
{
#if defined(CONFIG_SOUND)
	if (s_chime_active)
		return;
	s_chime_peak = showlogo_chime_choose_peak();
	if (!s_chime_peak)
		return;
	taskENTER_CRITICAL();
	if (s_chime_active) {
		taskEXIT_CRITICAL();
		return;
	}
	s_chime_cancel = 0;
	s_chime_active = 1;
	taskEXIT_CRITICAL();
	showlogo_play_pcm_chime(path);
	s_chime_active = 0;
#else
	(void)path;
#endif
}

#ifndef VF320_LOGO_FPS
#define VF320_LOGO_FPS 25   /* fps; freerun decode paces the panel */
#endif

/* VF320: restored vendor helpers (feed/zoom/dis-backup) that a
 * refactor edit dropped; needed by vf_session_ensure + play below. */
#if defined(CONFIG_BOOT_ZOOM)
static void api_set_display_zoom(int s_x, int s_y, int s_w, int s_h, int d_x, int d_y, int d_w, int d_h){
    struct dis_zoom dz = { 0 };
    dz.layer = DIS_LAYER_MAIN;
    dz.distype = DIS_TYPE_HD;
    dz.src_area.x = s_x;
    dz.src_area.y = s_y;
    dz.src_area.w = s_w;
    dz.src_area.h = s_h;
    dz.dst_area.x = d_x;
    dz.dst_area.y = d_y;
    dz.dst_area.w = d_w;
    dz.dst_area.h = d_h;

    int fd = -1;
    fd = open("/dev/dis", O_WRONLY);
    if(fd < 0){
        return;
    }
    ioctl(fd , DIS_SET_ZOOM , &dz);
    close(fd);
}

static int sys_param_get_disp_rect(uint16_t *x, uint16_t *y, uint16_t *w, uint16_t *h)
{
    struct persistentmem_node_create new_node;
    struct persistentmem_node node;
    int fd;
    struct sysdata sys_data = {0};
    fd = open("/dev/persistentmem", O_RDWR);
    if (fd < 0) {
        printf("Open /dev/persistentmem failed (%d)\n", fd);
        return -1;
    }

    node.id = PERSISTENTMEM_NODE_ID_SYSDATA;
    node.offset = 0;
    node.size = sizeof(struct sysdata);
    node.buf = &sys_data;
    if (ioctl(fd, PERSISTENTMEM_IOCTL_NODE_GET, &node) < 0) {
        return -1;
    }
    *x = sys_data.disp_rect_x;
    *y = sys_data.disp_rect_y;
    *w = sys_data.disp_rect_w;
    *h = sys_data.disp_rect_h;
    printf("disp_rect: x: %d, y: %d, w: %d, h: %d\n", *x, *y, *w, *h);
    close(fd);
    return 0;
}

static void boot_logo_zoom(void)
{
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t w = 0;
    uint16_t h = 0;
    if(sys_param_get_disp_rect(&x, &y, &w, &h) == 0){
        if(w > 0 && h > 0){
            api_set_display_zoom(0,0,1920,1080,x, y, w, h);
        }
    }
}

#endif

#define VF320_LOGO_FPS 25
#define VF320_LOGO_FRAME_MS (1000 / VF320_LOGO_FPS)

static int showlogo_raw_h264_feed(int video_fd, const void *data, uint32_t len,
				  int32_t pts)
{
	AvPktHd pkthd = { 0 };

	pkthd.pts = pts;
	pkthd.dur = VF320_LOGO_FRAME_MS;
	pkthd.size = len;
	pkthd.flag = AV_PACKET_ES_DATA;

	if (video_rotate != ROTATE_TYPE_0)
		pkthd.video_rotate_mode = video_rotate_mode;
	if (video_mirror_mode != 0)
		pkthd.video_mirror_mode = video_mirror_mode;

	if (write(video_fd, (uint8_t *)&pkthd, sizeof(AvPktHd)) != sizeof(AvPktHd))
		return -1;
	if (write(video_fd, data, len) != (int)len)
		return -1;

	return 0;
}

static int showlogo_h264_start_code_len(const uint8_t *data, uint32_t len,
					uint32_t off)
{
	if (off + 3 <= len && data[off] == 0 && data[off + 1] == 0 &&
	    data[off + 2] == 1)
		return 3;
	if (off + 4 <= len && data[off] == 0 && data[off + 1] == 0 &&
	    data[off + 2] == 0 && data[off + 3] == 1)
		return 4;
	return 0;
}

static uint32_t showlogo_h264_find_start_code(const uint8_t *data,
					      uint32_t len, uint32_t off,
					      int *sc_len)
{
	uint32_t i;

	for (i = off; i + 3 <= len; i++) {
		int cur = showlogo_h264_start_code_len(data, len, i);

		if (cur) {
			if (sc_len)
				*sc_len = cur;
			return i;
		}
	}

	if (sc_len)
		*sc_len = 0;
	return len;
}

/* VF320 fast boot (2026-11-17): set to stop feeding the current clip at the next access unit;
 * the panel keeps the last decoded frame. Used to cut the looping logo when the OS is ready. */
static volatile int s_feed_abort = 0;

static int showlogo_raw_h264_feed_access_units(int video_fd, const uint8_t *data,
					       uint32_t len)
{
	uint32_t pos;
	uint32_t au_start;
	uint32_t frames = 0;
	int sc_len = 0;

	pos = showlogo_h264_find_start_code(data, len, 0, &sc_len);
	if (pos >= len || !sc_len)
		return showlogo_raw_h264_feed(video_fd, data, len, 0);

	au_start = pos;
	pos = showlogo_h264_find_start_code(data, len, pos + sc_len, &sc_len);

	while (pos < len && sc_len) {
		uint8_t nal_type = 0;
		uint32_t nal_off = pos + sc_len;
		uint32_t next;
		int next_sc_len = 0;

		if (nal_off < len)
			nal_type = data[nal_off] & 0x1f;
		next = showlogo_h264_find_start_code(data, len, nal_off + 1,
						     &next_sc_len);

		if (s_feed_abort) {
			printf("VF320 raw logo: cut after %lu access units\n", (unsigned long)frames);
			return 0;
		}
		if (nal_type == 9 && pos > au_start) {
			if (showlogo_raw_h264_feed(video_fd, data + au_start,
						   pos - au_start,
						   frames * VF320_LOGO_FRAME_MS) != 0)
				return -1;
			frames++;
			usleep(VF320_LOGO_FRAME_MS * 1000);
			au_start = pos;
		}

		pos = next;
		sc_len = next_sc_len;
	}

	if (au_start < len && !s_feed_abort) {
		if (showlogo_raw_h264_feed(video_fd, data + au_start,
					   len - au_start,
					   frames * VF320_LOGO_FRAME_MS) != 0)
			return -1;
		frames++;
		usleep(VF320_LOGO_FRAME_MS * 1000);
	}

	printf("VF320 raw logo: fed %lu access units @%d fps\n",
	       (unsigned long)frames, VF320_LOGO_FPS);
	return 0;
}

static int showlogo_dis_backup_mp(void)
{
	int fd;
	int distype = DIS_TYPE_HD;

	fd = open("/dev/dis", O_WRONLY);
	if (fd < 0) {
		printf("VF320 raw logo: open /dev/dis backup failed\n");
		return -1;
	}

	if (ioctl(fd, DIS_BACKUP_MP, distype) != 0) {
		printf("VF320 raw logo: DIS_BACKUP_MP failed\n");
		close(fd);
		return -1;
	}

	close(fd);
	return 0;
}

static int showlogo_dis_free_backup_mp(void)
{
	int fd;
	int distype = DIS_TYPE_HD;

	fd = open("/dev/dis", O_WRONLY);
	if (fd < 0)
		return -1;

	ioctl(fd, DIS_FREE_BACKUP_MP, distype);
	close(fd);
	return 0;
}


/* VF320: ONE persistent decoder session for the whole boot sequence. Every
 * clip starts with SPS/PPS+IDR, so clips can be fed back-to-back into the same
 * session — no VIDDEC_RLS/re-init between clips, which was the visible micro-
 * freeze at every status change. The last frame holds naturally while the
 * decoder starves. Closed only by showlogo_shutdown_for_os(). */
static int s_vf_fd = -1;

static int vf_session_ensure(void)
{
	struct video_config vcfg = { 0 };

	if (s_vf_fd >= 0)
		return s_vf_fd;

	get_video_rotate();
	showlogo_dis_free_backup_mp();

	vcfg.codec_id = HC_AVCODEC_ID_H264;
	vcfg.sync_mode = 0;
	vcfg.quick_mode = 3;
	vcfg.decode_mode = VDEC_WORK_MODE_KSHM;
	vcfg.pic_width = 1280;
	vcfg.pic_height = 720;
	vcfg.frame_rate = VF320_LOGO_FPS * 1000;
	vcfg.pixel_aspect_x = 1;
	vcfg.pixel_aspect_y = 1;
	vcfg.preview = 0;
	vcfg.extradata_size = 0;
	vcfg.rotate_enable = 1;
	vcfg.rotate_type = video_rotate;
	vcfg.mirror_type = video_mirror_mode;
	vcfg.kshm_size = 0x200000;

	s_vf_fd = open("/dev/viddec", O_RDWR);
	if (s_vf_fd < 0)
		return -1;
	if (ioctl(s_vf_fd, VIDDEC_INIT, &vcfg) != 0) {
		close(s_vf_fd);
		s_vf_fd = -1;
		return -1;
	}
	ioctl(s_vf_fd, VIDDEC_START, 0);
#if defined(CONFIG_BOOT_ZOOM)
	boot_logo_zoom();
#endif
	printf("VF320 raw logo: persistent session up\n");
	return s_vf_fd;
}

static int showlogo_raw_h264_play(const char *path, bool play_chime)
{
	FILE *fp = NULL;
	uint8_t *data = NULL;
	long len;
	int video_fd;
	int ret = -1;
	uint8_t aud_nal[5] = { 0x00, 0x00, 0x00, 0x01, 0x09 };

	if (!path)
		return -1;

	fp = fopen(path, "rb");
	if (!fp)
		return -1;

	if (fseek(fp, 0, SEEK_END) != 0)
		goto out;
	len = ftell(fp);
	if (len <= 0)
		goto out;
	if (fseek(fp, 0, SEEK_SET) != 0)
		goto out;

	data = malloc(len);
	if (!data)
		goto out;
	if (fread(data, 1, len, fp) != (size_t)len)
		goto out;

	video_fd = vf_session_ensure();
	if (video_fd < 0)
		goto out;
	printf("VF320 raw logo: start %s len=%ld\n", path, len);

	if (play_chime)
		showlogo_start_pcm_chime("/etc/logo.pcm");
	if (showlogo_raw_h264_feed_access_units(video_fd, data,
						(uint32_t)len) != 0) {
		printf("VF320 raw logo: feed data failed\n");
		goto out;
	}
	showlogo_raw_h264_feed(video_fd, aud_nal, sizeof(aud_nal), -1);
	ret = 0;

out:
	if (data)
		free(data);
	if (fp)
		fclose(fp);
	return ret;
}

int showlogo_raw_h264(const char *path)
{
	return showlogo_raw_h264_play(path, true);
}

int showlogo_raw_h264_silent(const char *path)
{
	return showlogo_raw_h264_play(path, false);
}

/* VF320: loop a status clip on a background task so the animation keeps playing
 * while the main thread does a BLOCKING check (e.g. the dual-boot USB-stick
 * poll). The old one-shot play left the last frame frozen for the whole wait -
 * THAT was the visible "freeze", not the wait length. */
static volatile int s_status_loop_run = 0;
static volatile int s_status_loop_done = 1;

static void showlogo_status_loop_task(void *arg)
{
	const char *path = (const char *)arg;
	uint8_t aud_nal[5] = { 0x00, 0x00, 0x00, 0x01, 0x09 };
	FILE *fp = NULL;
	uint8_t *data = NULL;
	long len = 0;
	int fd;

	/* VF320: seamless loop on the SHARED persistent session — the clip is
	 * loop-closed (integer spinner turns), fed back-to-back; kshm write
	 * blocks when full = natural pacing, zero re-init hitches. */
	fp = fopen(path, "rb");
	if (!fp)
		goto out;
	if (fseek(fp, 0, SEEK_END) != 0)
		goto out;
	len = ftell(fp);
	if (len <= 0 || fseek(fp, 0, SEEK_SET) != 0)
		goto out;
	data = malloc(len);
	if (!data || fread(data, 1, len, fp) != (size_t)len)
		goto out;
	fclose(fp);
	fp = NULL;

	fd = vf_session_ensure();
	if (fd < 0)
		goto out;
	printf("VF320 raw logo: seamless loop %s len=%ld\n", path, len);

	while (s_status_loop_run) {
		if (showlogo_raw_h264_feed_access_units(fd, data,
							(uint32_t)len) != 0)
			break;
		showlogo_raw_h264_feed(fd, aud_nal, sizeof(aud_nal), -1);
	}

out:
	if (fp)
		fclose(fp);
	if (data)
		free(data);
	s_status_loop_done = 1;
	vTaskDelete(NULL);
}

void showlogo_status_loop_start(const char *path)
{
	if (!path || s_status_loop_run)
		return;
	s_status_loop_run = 1;
	s_status_loop_done = 0;
	if (xTaskCreate(showlogo_status_loop_task, "logo_stat", 0x4000,
			(void *)path, portPRI_TASK_NORMAL, NULL) != pdPASS) {
		s_status_loop_run = 0;
		s_status_loop_done = 1;
		showlogo_raw_h264_silent(path);   /* fallback: one-shot */
	}
}

void showlogo_status_loop_stop(void)
{
	int guard = 0;

	if (!s_status_loop_run)
		return;
	s_status_loop_run = 0;
	/* VF320 fast boot: cut the clip now instead of letting it run to its end (up to 3 s);
	 * the feeder notices within one 40 ms frame and releases /dev/viddec */
	s_feed_abort = 1;
	while (!s_status_loop_done && guard++ < 300)
		usleep(10000);
	s_feed_abort = 0;
}

int showlogo_status_loop_running(void)
{
	return s_status_loop_run;
}

/*
 * VF320: FULL AV shutdown before handing the SoC to an OS (Linux bootm) or to
 * the flash-writer (hcfota). Root cause of the Debian heavy-I/O panics: after
 * each clip we release the decoder with fillblack=0 + DIS_BACKUP_MP, so the
 * display path keeps a 720x480x2 YUV "last frame" buffer in *bl heap DRAM*
 * (seen live at phys 0x04C87000) and keeps refreshing it long after the OS
 * owns that memory -> silent zero-scribble over kernel slab. Blank the video
 * plane, free the backup frame, and drain any chime DMA so NOTHING touches
 * DRAM after the jump. The fadeout clip ends black, so this is visually free.
 */

/*
 * VF320 Linux handoff: stop decoder/audio users of BL heap, but keep the display
 * output path enabled. The Linux hc16xx-fb module only programs the GMA layer;
 * if the BL also disables DIS main/output here, /dev/fb0 registers but the panel
 * remains dark. OTA/HCRTOS still use the full showlogo_shutdown_for_os().
 */
/* VF320 fast boot (2026-11-17): hand the panel to Linux with the video plane ON, showing a
 * black 640x360 tile-mode-1 frame at fixed DRAM the menu adopts (agreed with the luxmenud
 * intro: if 0x18808190 bit 21 is set and 0x18808164 == 0x04B01000 it dissolves from this
 * picture instead of starting from black). The buffers lie above Linux's mem=71M and inside
 * the loader's kshm MMZ, which is idle once the decoder is released, so this runs last.
 * Register sequence = vp_show() from luxmips/src/luxcast/vplane.h (proven under Linux on the
 * display engine state this loader leaves); coefficients = vplane_coef.h. */
#include "vf320_vplane_coef.h"
#define VF_HO_COEF	0x04B00000u
#define VF_HO_Y		0x04B01000u
#define VF_HO_C		0x04B3D000u
#define VF_HO_W		640u
#define VF_HO_H		360u
#define VF_HO_YSZ	(40u * 512u * 12u)	/* wmb 40 x 12 tile rows */
#define VF_HO_CSZ	(40u * 512u * 6u)
#define VF_DE_RD(o)	(*(volatile uint32_t *)(0xB8808000u + (o)))
#define VF_DE_WR(o, v)	(*(volatile uint32_t *)(0xB8808000u + (o)) = (v))

static uint32_t vf_ho_pack_h(uint32_t v)
{
	return ((v >> 16) & 0x1f) | ((v << 8) & 0x7ff00) | ((v << 13) & 0x1f000000);
}

static uint32_t vf_ho_pack_v(int32_t v)
{
	return (((uint32_t)v >> 12) & 0x3f) | (((uint32_t)v << 8) & 0x7f00) |
	       (((uint32_t)v << 17) & 0x1f000000);
}

/* Tile mode 1: 16x32 tiles of 512 bytes, rows 1 and 2 of every four swapped (vplane.h). */
static inline uint32_t vf_ho_toff(unsigned wmb, unsigned x, unsigned y)
{
	unsigned dy = y & 31;

	dy = (dy & ~3u) | ((dy & 1) << 1) | ((dy & 2) >> 1);
	return (wmb * (y >> 5) + (x >> 4)) * 512 + dy * 16 + (x & 15);
}

/* 2026-11-17 v3: hand-off picture = the frame the plane shows right now (the logo, cut on its
 * last frame), 2x2-averaged to 640x360 and dimmed to ~45 % (Y towards 16, CbCr towards 128).
 * The plane scans the decoder's vertically flipped scaler copy, i.e. already in panel order,
 * so a straight copy is "bottom-up" exactly like luxmenu's plane_put_y/plane_put_c. Only for
 * the known 1280x720 tile-mode-1 plane at sane addresses; otherwise black. Uncached reads,
 * ~350k words: tens of ms (the 0.72 s fade it replaces is gone). Returns 1 when captured. */
#define VF_HO_DIM	256	/* v5: copy at full brightness; showlogo_handoff_dim_ramp() dims */
static unsigned s_ho_dx = 0, s_ho_dy = 0, s_ho_dw = 1280, s_ho_dh = 720;
static int showlogo_handoff_capture(void)
{
	uint32_t ctrl = VF_DE_RD(0x190), size = VF_DE_RD(0x17c), st = (VF_DE_RD(0x178) >> 16) & 0x1ff;
	uint32_t wx = VF_DE_RD(0x180), wy = VF_DE_RD(0x184), crop = VF_DE_RD(0x174);
	unsigned x0 = wx >> 16 & 0xfff, x1 = wx & 0xfff, y0 = wy >> 16 & 0xfff, y1 = wy & 0xfff;
	uint32_t ys = VF_DE_RD(0x964) & 0x0fffffff, cs = VF_DE_RD(0x16c) & 0x0fffffff;
	uint8_t *yd = (uint8_t *)(0xA0000000u | VF_HO_Y), *cd = (uint8_t *)(0xA0000000u | VF_HO_C);
	unsigned x, y, i;

	memset(yd, 16, VF_HO_YSZ);
	memset(cd, 128, VF_HO_CSZ);
	printf("VF320: handoff geometry: ctrl=%08x src=%08x stride=%u crop=%08x win x=%08x y=%08x "
	       "scale %08x %08x %08x %08x init %08x %08x %08x\n", (unsigned)ctrl, (unsigned)size, (unsigned)st,
	       (unsigned)crop, (unsigned)wx, (unsigned)wy, (unsigned)VF_DE_RD(0x110), (unsigned)VF_DE_RD(0x114),
	       (unsigned)VF_DE_RD(0x118), (unsigned)VF_DE_RD(0x11c), (unsigned)VF_DE_RD(0x100),
	       (unsigned)VF_DE_RD(0x104), (unsigned)VF_DE_RD(0x10c));
	/* the hand-off frame goes exactly where the logo was (window of the live plane) */
	if (x1 > x0 && y1 > y0 && x1 < 1920 && y1 < 1080) {
		s_ho_dx = x0;
		s_ho_dw = x1 - x0 + 1;
		s_ho_dy = y0;
		s_ho_dh = y1 - y0 + 1;
	}
	if (crop || !(ctrl & (1u << 21)) || ((ctrl >> 1) & 7) != 1 || size != ((720u << 16) | 1280u) || st != 80 ||
	    ys < 0x04000000u || ys + 80u * 512 * 23 > 0x08000000u ||
	    cs < 0x04000000u || cs + 80u * 512 * 12 > 0x08000000u) {
		printf("VF320: handoff capture skipped (ctrl=%08x size=%08x stride=%u Y=%08x C=%08x) -> black\n",
		       (unsigned)ctrl, (unsigned)size, (unsigned)st, (unsigned)ys, (unsigned)cs);
		return 0;
	}
	for (y = 0; y < VF_HO_H; y++) {
		for (x = 0; x < VF_HO_W; x += 16) {
			union { uint32_t w[8]; uint8_t b[32]; } r0, r1;
			union { uint32_t w[4]; uint8_t b[16]; } o;
			const volatile uint32_t *a = (const volatile uint32_t *)(0xA0000000u | (ys + vf_ho_toff(80, 2 * x, 2 * y)));
			const volatile uint32_t *b = (const volatile uint32_t *)(0xA0000000u | (ys + vf_ho_toff(80, 2 * x + 16, 2 * y)));
			const volatile uint32_t *c = (const volatile uint32_t *)(0xA0000000u | (ys + vf_ho_toff(80, 2 * x, 2 * y + 1)));
			const volatile uint32_t *d = (const volatile uint32_t *)(0xA0000000u | (ys + vf_ho_toff(80, 2 * x + 16, 2 * y + 1)));
			volatile uint32_t *out = (volatile uint32_t *)(yd + vf_ho_toff(40, x, y));

			for (i = 0; i < 4; i++) {
				r0.w[i] = a[i]; r0.w[4 + i] = b[i];
				r1.w[i] = c[i]; r1.w[4 + i] = d[i];
			}
			for (i = 0; i < 16; i++) {
				int v = (r0.b[2 * i] + r0.b[2 * i + 1] + r1.b[2 * i] + r1.b[2 * i + 1] + 2) >> 2;
				v = 16 + (((v < 16 ? 16 : v) - 16) * VF_HO_DIM >> 8);
				o.b[i] = (uint8_t)v;
			}
			for (i = 0; i < 4; i++)
				out[i] = o.w[i];
		}
	}
	for (y = 0; y < VF_HO_H / 2; y++) {
		for (x = 0; x < VF_HO_W; x += 16) {	/* x = CbCr byte column, 8 pairs per group */
			union { uint32_t w[8]; uint8_t b[32]; } r0, r1;
			union { uint32_t w[4]; uint8_t b[16]; } o;
			const volatile uint32_t *a = (const volatile uint32_t *)(0xA0000000u | (cs + vf_ho_toff(80, 2 * x, 2 * y)));
			const volatile uint32_t *b = (const volatile uint32_t *)(0xA0000000u | (cs + vf_ho_toff(80, 2 * x + 16, 2 * y)));
			const volatile uint32_t *c = (const volatile uint32_t *)(0xA0000000u | (cs + vf_ho_toff(80, 2 * x, 2 * y + 1)));
			const volatile uint32_t *d = (const volatile uint32_t *)(0xA0000000u | (cs + vf_ho_toff(80, 2 * x + 16, 2 * y + 1)));
			volatile uint32_t *out = (volatile uint32_t *)(cd + vf_ho_toff(40, x, y));

			for (i = 0; i < 4; i++) {
				r0.w[i] = a[i]; r0.w[4 + i] = b[i];
				r1.w[i] = c[i]; r1.w[4 + i] = d[i];
			}
			for (i = 0; i < 16; i++) {	/* out byte i: Cb (even) / Cr (odd) of pair i/2 */
				unsigned j = (i >> 1) * 4 + (i & 1);
				int v = (r0.b[j] + r0.b[j + 2] + r1.b[j] + r1.b[j + 2] + 2) >> 2;
				o.b[i] = (uint8_t)(128 + ((v - 128) * VF_HO_DIM >> 8));
			}
			for (i = 0; i < 4; i++)
				out[i] = o.w[i];
		}
	}
	return 1;
}

/* v5: dim the shown copy in place, 8 steps of x232/256 (~45 % total) ~35 ms apart, so the
 * picture eases down instead of stepping (byte-wise: tiling does not matter). */
static void showlogo_handoff_dim_ramp(void)
{
	volatile uint32_t *y = (volatile uint32_t *)(0xA0000000u | VF_HO_Y);
	volatile uint32_t *c = (volatile uint32_t *)(0xA0000000u | VF_HO_C);
	unsigned step, i;

	for (step = 0; step < 8; step++) {
		for (i = 0; i < VF_HO_YSZ / 4; i++) {
			uint32_t w = y[i], o = 0;
			unsigned k;
			for (k = 0; k < 32; k += 8) {
				int v = (int)(w >> k & 255);
				v = 16 + (((v < 16 ? 16 : v) - 16) * 232 >> 8);
				o |= (uint32_t)v << k;
			}
			y[i] = o;
		}
		for (i = 0; i < VF_HO_CSZ / 4; i++) {
			uint32_t w = c[i], o = 0;
			unsigned k;
			for (k = 0; k < 32; k += 8) {
				int v = (int)(w >> k & 255);
				v = 128 + ((v - 128) * 232 >> 8);
				o |= (uint32_t)(v & 255) << k;
			}
			c[i] = o;
		}
		usleep(15000);
	}
}

static void showlogo_handoff_plane_show(void)
{
	const unsigned sw = VF_HO_W, sh = VF_HO_H, dx = s_ho_dx, dy = s_ho_dy, dw = s_ho_dw, dh = s_ho_dh;
	const unsigned wmb = (VF_HO_W + 15) >> 4;
	uint32_t ctrl, yh = (uint32_t)(((uint64_t)sw << 16) / dw), yv = (uint32_t)(((uint64_t)sh << 12) / dh);

	memcpy((void *)(0xA0000000u | VF_HO_COEF), vplane_coef, sizeof(vplane_coef));

	ctrl = VF_DE_RD(0x190);
	VF_DE_WR(0x190, ctrl | 1);
	VF_DE_WR(0x160, 0);
	VF_DE_WR(0x164, VF_HO_Y); VF_DE_WR(0x168, VF_HO_Y);
	VF_DE_WR(0x16c, VF_HO_C); VF_DE_WR(0x170, VF_HO_C);
	VF_DE_WR(0x178, (VF_DE_RD(0x178) & 0xfe00ffff) | (wmb << 16));
	VF_DE_WR(0x1e0, 0);
	VF_DE_WR(0x194, VF_DE_RD(0x194) & ~1u);
	VF_DE_WR(0x110, vf_ho_pack_h(yh));
	VF_DE_WR(0x114, vf_ho_pack_v((int32_t)yv));
	VF_DE_WR(0x118, vf_ho_pack_h((uint32_t)((((uint64_t)(sw / 2)) << 16) / dw)));
	VF_DE_WR(0x11c, vf_ho_pack_v((int32_t)(yv / 2)));
	VF_DE_WR(0x100, 0); VF_DE_WR(0x108, 0);
	VF_DE_WR(0x104, 0); VF_DE_WR(0x1c8, 0);
	VF_DE_WR(0x10c, vf_ho_pack_v(-1024)); VF_DE_WR(0x1cc, 0);
	VF_DE_WR(0x134, (dx + dw - 1) << 16); VF_DE_WR(0x138, (dx + dw - 1) << 16);
	VF_DE_WR(0x13c, 0); VF_DE_WR(0x140, 0); VF_DE_WR(0x144, 1); VF_DE_WR(0x148, 1);
	VF_DE_WR(0x174, 0);
	VF_DE_WR(0x17c, (sh << 16) | sw);
	VF_DE_WR(0x178, (VF_DE_RD(0x178) & ~0x1ffu) | wmb);
	VF_DE_WR(0x180, (dx << 16) | (dx + dw - 1));
	VF_DE_WR(0x184, (dy << 16) | (dy + dh - 1));
	VF_DE_WR(0x1bc, VF_DE_RD(0x1bc) & ~1u);
	VF_DE_WR(0x1e4, VF_HO_COEF);
	ctrl &= ~((7u << 1) | (1u << 4) | (3u << 6) | (3u << 9) | (1u << 15) | (1u << 16) | (3u << 17) |
		  (1u << 24) | (1u << 26) | (1u << 28));
	ctrl |= (1u << 1) | (1u << 14) | (1u << 17) | (1u << 21) | (1u << 29);
	VF_DE_WR(0x190, ctrl | 1);
	VF_DE_WR(0x190, ctrl & ~1u);
}

void showlogo_shutdown_for_linux(void)
{
	struct dis_win_onoff won = { 0 };
	int fd;
	int guard = 0;

	showlogo_status_loop_stop();

	/* v7: after boot_fadeout.264, fill the hand-off plane with pure black (Y=16, CbCr=128)
	 * so no frozen half-dark frame remains on screen during Linux kernel decompression. */
	s_ho_dx = 0;
	s_ho_dy = 0;
	s_ho_dw = 1280;
	s_ho_dh = 720;
	memset((void *)(0xA0000000u | VF_HO_Y), 16, VF_HO_YSZ);
	memset((void *)(0xA0000000u | VF_HO_C), 128, VF_HO_CSZ);
	showlogo_handoff_plane_show();
	printf("VF320: Linux handoff: video plane ON, black 640x360 win %u,%u %ux%u Y@0x%08x C@0x%08x coef@0x%08x\n",
	       s_ho_dx, s_ho_dy, s_ho_dw, s_ho_dh, VF_HO_Y, VF_HO_C, VF_HO_COEF);

	/* close the persistent decoder session and blank its video plane */
	if (s_vf_fd >= 0) {
		struct vdec_rls_param rls = { 0 };
		rls.closevp = 1;
		rls.fillblack = 1;
		ioctl(s_vf_fd, VIDDEC_RLS, (unsigned long)&rls);
		close(s_vf_fd);
		s_vf_fd = -1;
	}

	showlogo_dis_free_backup_mp();

	/* Do not power down the DIS controller, LCD timing, or GMA layers here (Linux's
	 * hc16xx-fb only programs GMA). Leave MAIN ON with the black hand-off frame. */
	(void)won;
	(void)fd;
	showlogo_handoff_plane_show();	/* again: the decoder release may have closed MAIN */
	/* a chime was asked to fade (showlogo_chime_fade_out): let it end, then drain */
	showlogo_chime_wait(400);
	s_chime_cancel = 1;
	while (s_chime_active && guard++ < 350)
		usleep(10000);
	printf("VF320: AV quiet handoff for Linux done (DIS kept on), ctrl=%08x\n", (unsigned)VF_DE_RD(0x190));
}

void showlogo_shutdown_for_os(void)
{
	struct dis_win_onoff won = { 0 };
	int fd;
	int guard = 0;

	showlogo_status_loop_stop();

	/* Cancel and drain before handing off memory owned by the bootloader. */
	s_chime_cancel = 1;
	while (s_chime_active && guard++ < 550)
		usleep(10000);

	/* close the persistent decoder session (discard queue, blank plane) */
	if (s_vf_fd >= 0) {
		struct vdec_rls_param rls = { 0 };
		rls.closevp = 1;
		rls.fillblack = 1;
		ioctl(s_vf_fd, VIDDEC_RLS, (unsigned long)&rls);
		close(s_vf_fd);
		s_vf_fd = -1;
	}

	fd = open("/dev/dis", O_WRONLY);
	if (fd >= 0) {
		won.distype = DIS_TYPE_HD;
		won.layer = DIS_LAYER_MAIN;
		won.on = 0;
		ioctl(fd, DIS_SET_WIN_ONOFF, &won);
		close(fd);
	}
	showlogo_dis_free_backup_mp();
	printf("VF320: AV shutdown for OS/flash handoff done\n");
}

static void showlogo_thread(void *args)
{
	logoshow *lgs = (logoshow *)args;
	void *avfile = lgs->file;
	hc_avread avread = lgs->read;

	int ret, i;
	uint32_t tag = 0;
	uint16_t version = 0;
	uint16_t nb_streams = 0;
	uint32_t codec_id = 0;

	struct audio_config *acfg = NULL;
	void *aext = NULL;
	int write_aextra = 0;

	struct video_config *vcfg = NULL;
	void *vext = NULL;
	int write_vextra = 0;

	int video_fd = -1;
	int video_idx = -1;
	int audio_fd = -1;
	int audio_idx = -1;

	AvPktHd pkthd = { 0 };
	uint32_t frm_hdr = 0;
	uint32_t pts = 0;
	void *data = NULL;
	int data_size = 0;
	uint32_t size = 0;
	uint32_t idx = 0;
	uint32_t video_frames = 0;
	int eos = 0;

	/* check if it a logo av. */
	avread(&tag, sizeof(uint32_t), avfile);
	if (tag != MKTAG('h', 'c', 'a', 'v')) {
		goto err;
	}

	/* version check */
	avread(&version, sizeof(uint16_t), avfile);
	if (version != 0) {
		goto err;
	}

	/* how many stream tracks */
	avread(&nb_streams, sizeof(uint16_t), avfile);
	if (nb_streams == 0) {
		goto err;
	}

    get_video_rotate();

	/* read stream tracks infos */
	for (i = 0; i < nb_streams; i++) {
		avread(&codec_id, sizeof(uint32_t), avfile);
		if (codec_id < HC_AVCODEC_ID_FIRST_AUDIO && codec_id != 0) {
			/* it is a video */
			uint16_t width = 0;
			uint16_t height = 0;
			uint32_t frame_rate = 0;
			uint32_t extradata_size = 0;

			avread(&width, 2, avfile);
			avread(&height, 2, avfile);
			avread(&frame_rate, 4, avfile);
			avread(&extradata_size, 4, avfile);
			if (extradata_size > 0) {
				vext = realloc(vext, extradata_size);
				if (!vext) {
					goto err;
				}
				avread(vext, extradata_size, avfile);
			}

			/* keep the first video info */
			if (!vcfg) {
				vcfg = malloc(sizeof(struct video_config));
				if (!vcfg) {
					goto err;
				}
				memset(vcfg, 0, sizeof(struct video_config));

				vcfg->codec_id = codec_id;
				vcfg->sync_mode = 1;
				if (codec_id == HC_AVCODEC_ID_H264)
					vcfg->quick_mode = 3;
				vcfg->decode_mode = VDEC_WORK_MODE_KSHM;

                if(video_rotate != ROTATE_TYPE_0 ||video_mirror_mode != 0){
                    vcfg->rotate_enable = 1;
                    vcfg->rotate_type = video_rotate;
                }

				if(video_mirror_mode!=0)
				{
					vcfg->mirror_type=video_mirror_mode;
				}

				if (width > 0 && height > 0) {
					vcfg->pic_width = width;
					vcfg->pic_height = height;
				} else {
					vcfg->pic_width = 1280;
					vcfg->pic_height = 720;
				}
				/* VF320: viddec frame_rate is milli-fps (the firmware's com_logo
				 * uses 60*1000 for 60fps). logo.hc carries plain fps (e.g. 25),
				 * so scale it up; without this the decoder can't pace the freerun
				 * video and the clip flashes by. Fallback to 25fps if unset. */
				vcfg->frame_rate = frame_rate ?
					(frame_rate < 1000 ? frame_rate * 1000 : frame_rate) : 25000;
				vcfg->kshm_size = 0x200000;

				vcfg->pixel_aspect_x = 1;
				vcfg->pixel_aspect_y = 1;
				vcfg->preview = 0;
				vcfg->extradata_size = extradata_size;
				if (vcfg->extradata_size > 0) {
					if (vcfg->extradata_size > 512) {
						write_vextra = 1;
						vcfg->extradata_mode = 1;
					} else {
						vcfg->extradata_mode = 0;
						memcpy(vcfg->extra_data, vext,
						       vcfg->extradata_size);
					}
				}
				video_idx = i;
			}
		} else if (codec_id < HC_AVCODEC_ID_FIRST_SUBTITLE &&
			   codec_id != 0) {
			/* it is an audio */
			uint8_t bitdepth = 0;
			uint8_t channels = 0;
			uint32_t bit_rate = 0;
			uint32_t sample_rate = 0;
			uint32_t block_align = 0;
			uint32_t extradata_size = 0;

			avread(&bitdepth, 1, avfile);
			avread(&channels, 1, avfile);
			avread(&bit_rate, 4, avfile);
			avread(&sample_rate, 4, avfile);
			avread(&block_align, 4, avfile);
			avread(&extradata_size, 4, avfile);
			if (extradata_size > 0) {
				aext = realloc(aext, extradata_size);
				if (!aext) {
					goto err;
				}
				avread(aext, extradata_size, avfile);
			}

			/* keep the first audio info */
			if (!acfg) {
				acfg = malloc(sizeof(struct audio_config));
				if (!acfg) {
					goto err;
				}
				memset(acfg, 0, sizeof(struct audio_config));

				acfg->kshm_size = 0x80000;
				acfg->codec_id = codec_id;
				acfg->sync_mode = 2;
				acfg->bits_per_coded_sample = bitdepth;
				acfg->channels = channels;
				acfg->bit_rate = bit_rate;
				acfg->sample_rate = sample_rate;
				acfg->block_align = block_align;
				acfg->extradata_size = extradata_size;
				if (acfg->extradata_size > 0) {
					if (acfg->extradata_size > 512) {
						write_aextra = 1;
						acfg->extradata_mode = 1;
					} else {
						acfg->extradata_mode = 0;
						memcpy(acfg->extra_data, aext,
						       acfg->extradata_size);
					}
				}
				audio_idx = i;
			}
		} else {
			continue;
		}
	}

	/* open & config the auddec */
	printf("VF320 showlogo: streams parsed acfg=%p audio_idx=%d video_idx=%d\n",
	       (void *)acfg, audio_idx, video_idx);   /* VF320 boot-logo audio debug */
	if (0 && acfg) {  /* VF320: the bl audio sink is not wired to the DAC clock, so
			   * auddec opens but never streams -> it stalls the shared av
			   * clock and the video freezes ("pause task wait timeout").
			   * Play the logo VIDEO-ONLY, paced by frame_rate exactly like
			   * the firmware's com_logo. Flip back to `if (acfg)` once the
			   * bl i2so/DAC streaming path works (then sound returns too). */
		audio_fd = open("/dev/auddec", O_RDWR);
		printf("VF320 showlogo: /dev/auddec fd=%d\n", audio_fd);  /* VF320 */
		if (audio_fd >= 0) {
			api_set_i2so_gpio_mute(0);
			if (write_aextra) {
				AvPktHd pkthd = { 0 };
				/* first data, do not need block write, write ret must be ok*/
				pkthd.pts = 0;
				pkthd.size = acfg->extradata_size;
				pkthd.flag = AV_PACKET_EXTRA_DATA;
				ret = write(audio_fd, (uint8_t *)&pkthd,
					    sizeof(AvPktHd));
				if (ret != sizeof(AvPktHd)) {
					close(audio_fd);
					audio_fd = -1;
					audio_idx = -1;
				} else {
					ret = write(audio_fd, aext,
						    acfg->extradata_size);
					if (ret != (int)acfg->extradata_size) {
						close(audio_fd);
						audio_fd = -1;
						audio_idx = -1;
					}
				}
			}
			ret = ioctl(audio_fd, AUDDEC_INIT, acfg);
			if (ret < 0) {
				close(audio_fd);
				audio_fd = -1;
				audio_idx = -1;
			}
			ioctl(audio_fd, AUDDEC_START, 0);
			printf("auddec start success\n");
		}
	}

	/* open & config the viddec */
	if (vcfg) {
		video_fd = open("/dev/viddec", O_RDWR);
		if (video_fd >= 0) {

			if (audio_fd < 0) {
				/* freerun if only video */
				vcfg->sync_mode = 0;
			}

			if (write_vextra) {
				AvPktHd pkthd = { 0 };
				/* first data, do not need block write, write ret must be ok*/
				pkthd.pts = 0;
				pkthd.size = vcfg->extradata_size;
				pkthd.flag = AV_PACKET_EXTRA_DATA;
				ret = write(video_fd, (uint8_t *)&pkthd,
					    sizeof(AvPktHd));
				if (ret != sizeof(AvPktHd)) {
					close(video_fd);
					video_fd = -1;
					video_idx = -1;
				} else {
					ret = write(video_fd, vext,
						    vcfg->extradata_size);
					if (ret != (int)vcfg->extradata_size) {
						close(video_fd);
						video_fd = -1;
						video_idx = -1;
					}
				}
			}
			ret = ioctl(video_fd, VIDDEC_INIT, vcfg);
			if (ret < 0) {
				close(video_fd);
				video_fd = -1;
				video_idx = -1;
			}
			ioctl(video_fd, VIDDEC_START, 0);
#if defined(CONFIG_BOOT_ZOOM)
			boot_logo_zoom();
#endif
			printf("viddec start success\n");
		}
	}

	if (video_fd < 0 && audio_fd < 0)
		goto err;

	/* read frames and write them to auddec/viddec */
	while (lgs->play) {
		int fd;

		if (4 != avread(&frm_hdr, 4, avfile)) {
			break;
		}
		if (4 != avread(&pts, 4, avfile)) {
			break;
		}

		idx = frm_hdr & 0x7F;
		size = frm_hdr >> 8;
		if ((int)size > data_size) {
			data = realloc(data, size);
			if (!data) {
				break;
			}
			data_size = size;
		}
		if ((int)size != avread(data, size, avfile)) {
			break;
		}
		if ((int)idx == video_idx) {
			fd = video_fd;
		} else if ((int)idx == audio_idx) {
			fd = audio_fd;
		} else {
			continue;
		}

		if (fd < 0)
			continue;

		pkthd.pts = -1;  /* VF320: freerun -> the decoder paces by vcfg->frame_rate
				  * (com_logo style). Real PTS would need the av clock that
				  * the (disabled) audio sink isn't driving. */
		pkthd.dur = 0;
		pkthd.size = size;
		pkthd.flag = AV_PACKET_ES_DATA;

        if(video_rotate != ROTATE_TYPE_0){
            pkthd.video_rotate_mode = video_rotate_mode;
        }

		if(video_mirror_mode!=0)
		{
			pkthd.video_mirror_mode = video_mirror_mode;
		}
		if (0 != block_write(fd, (uint8_t *)&pkthd, sizeof(AvPktHd),
				     &lgs->play))
			break;

		if (0 != block_write(fd, data, size, &lgs->play))
			break;

		if (fd == video_fd)
			video_frames++;

		/* VF320: the decoder paces playback itself via vcfg->frame_rate + pts=-1
		 * (freerun), exactly like the firmware's com_logo. The old per-frame
		 * usleep here paced the FEED, not the display (the decoder buffers the
		 * fed frames), so it never actually animated -> removed. */
	}

	complete(&feed_completion);

	if (lgs->play && audio_fd < 0 && video_fd >= 0 && video_frames > 0) {
		uint32_t fps = 25;
		uint32_t wait_ms;

		if (vcfg && vcfg->frame_rate) {
			fps = vcfg->frame_rate >= 1000 ?
				vcfg->frame_rate / 1000 : vcfg->frame_rate;
			if (!fps)
				fps = 25;
		}

		wait_ms = video_frames * 1000 / fps;
		if (wait_ms < 500)
			wait_ms = 500;
		if (wait_ms > 6000)
			wait_ms = 6000;

		printf("VF320 showlogo: video-only wait %lu ms for %lu frames @%lu fps\n",
		       (unsigned long)wait_ms, (unsigned long)video_frames,
		       (unsigned long)fps);
		usleep(wait_ms * 1000);
	}

	/* write eos packet to auddec/viddec */
	if (lgs->play) {
		if (audio_fd >= 0) {
			//printf("audio write null packet\n");
			write_eos_packet(audio_fd, &lgs->play);
		}

		if (video_fd >= 0) {
			//printf("video write null packet\n");
			write_eos_packet(video_fd, &lgs->play);
		}
	}

	/* get real eos flag */
	if (audio_fd < 0 && video_fd >= 0)
		eos = 1;
	while (!eos && lgs->play) {
		if (audio_fd >= 0) {
			usleep(20 * 1000);
			ioctl(audio_fd, AUDDEC_CHECK_EOS, &eos);
		} else if (video_fd >= 0) {
			usleep(10 * 1000);
			ioctl(video_fd, VIDDEC_CHECK_EOS, &eos);
		} else {
			break;
		}
	}

err:
	if (audio_fd >= 0) {
		close(audio_fd);
	}

	if (video_fd >= 0) {
		struct vdec_rls_param rls = { 0 };
		rls.closevp = 1;
		rls.fillblack = 0;
		ioctl(video_fd, VIDDEC_RLS, (unsigned long)&rls);
		close(video_fd);
	}

	if (vcfg) {
		free(vcfg);
		vcfg = NULL;
	}

	if (vext) {
		free(vext);
		vext = NULL;
	}

	if (acfg) {
		free(acfg);
		acfg = NULL;
	}

	if (aext) {
		free(aext);
		aext = NULL;
	}

	complete(&completion);
	vTaskDelete(NULL);
}

void stop_show_logo(void)
{
	if (logo) {
		logo->play = 0;
		wait_for_completion(&completion);
		free(logo);
		logo = NULL;
	}
}

void wait_show_logo(void)
{
	if (logo) {
		wait_for_completion(&completion);
		free(logo);
		logo = NULL;
	}
}

void wait_show_logo_finish_feed(void)
{
	if (logo) {
		wait_for_completion(&feed_completion);
	}
}

void board_preboot_os(void)
{
	wait_show_logo();
}

int start_show_logo(void *file, hc_avread avread)
{
	int ret = -1;

	if (!file || !avread) {
		return -1;
	}

	if (logo) {
		stop_show_logo();
	}

	logo = malloc(sizeof(logoshow));
	if (!logo) {
		return -1;
	}

	memset(logo, 0, sizeof(logoshow));
	logo->file = file;
	logo->read = avread;
	logo->play = 1;
	init_completion(&completion);
	init_completion(&feed_completion);
	ret = xTaskCreate(showlogo_thread, "showlogo_thread", 0x2000, logo,
			  portPRI_TASK_NORMAL, &logo->task_id);
	if (ret != pdTRUE) {
		free(logo);
		logo = NULL;
	} else {
		ret = 0;
	}

	return ret;
}

static FILE *avfile = NULL;
static int hcread(void *buf, int size, void *file)
{
	fread(buf, 1, size, (FILE *)file);
}

int showlogo(int argc, char *argv[])
{
	int i = 0;

	if (argc < 2) {
		printf("ERROR arguments. Usage: <file>\n");
		return -1;
	}

	avfile = fopen(argv[1], "rb");

	if (!avfile) {
		return -1;
	}

#ifdef CONFIG_BOOT_HDMI_TX_CHECK_EDID
    hdmi_tx_edid_detect();
#endif

	return start_show_logo((void *)avfile, hcread);
}

CONSOLE_CMD(showlogo, NULL, showlogo, CONSOLE_CMD_MODE_SELF, "<file>")
