/******************************************************************************
Copyright (C) 2014-2016 广州敏视数码科技有限公司版权所有.

文件名：mpp_vi.c

作者: 许家铭    版本: v1.0.0(初始版本号)   日期: 2021-04-26

文件功能描述: 封装RK MPP视频输入模块功能

其他: // 其他内容说明

版本: v1.0.0(最新版本号)

历史记录: // 修改历史记录列表,每条记录应包括修改日期,作者及修改内容简述

*******************************************************************************/
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/msg.h>
#include <error.h>
#include <linux/ioctl.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <pthread.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "utils.h"
#include "mpp_vo.h"
#include "print.h"
#include "common.h"
// #include "board.h"
#include "../../../../include/board.h" 
#include "rkmedia_api.h"
#include "mpp_vi.h"
#include "media.h"
#include "mpp_gui.h"
#include "mpp_vosd.h"
#include "rk_isp.h"
#include "im2d.h"
#include "RgaUtils.h"
#include "rga.h"
#include <linux/videodev2.h>
#include "common_inc/rga/RgaApi.h"  
#include "common_inc/rga/drmrga.h"   
#include "mpp_com.h"               

#define RKMODULE_MAX_VC_CH 4
#define TOPVIEW_HEIGHT     360
#define TOPVIEW_WIDTH      640
#define PDVIEW_WIDTH       960
#define PDVIEW_HEIGHT      540
#define NORMALVIEW_WIDTH   1280
#define NORMALVIEW_HEIGHT  720
#define TOPVIEW_BANK       3
#define TOPVIEW_PIN        19

enum VI_VIEW {
    VI_NORMAL_VIEW = 0,
    VI_TOP_VIEW,
    VI_PD_VIEW
};

struct rkmodule_vc_fmt_info {
__u32 width[RKMODULE_MAX_VC_CH];
__u32 height[RKMODULE_MAX_VC_CH];
__u32 fps[RKMODULE_MAX_VC_CH];
} __attribute__ ((packed));

struct rkmodule_vc_hotplug_info {
__u8 detect_status;
} __attribute__ ((packed));


#define RKMODULE_GET_VC_FMT_INFO 		_IOR('V', BASE_VIDIOC_PRIVATE + 12, struct rkmodule_vc_fmt_info)
#define RKMODULE_GET_VC_HOTPLUG_INFO 	_IOR('V', BASE_VIDIOC_PRIVATE + 13, struct rkmodule_vc_hotplug_info)

#define GC2093_HIGH_TEMP_THRES		90700                           /* 高温逻辑触发阈值，大于该值时增益递减 */
#define GC2093_LOW_TEMP_THRES		85600                           /* 高温逻辑跳出阈值，小于该值时增益递增 */

/* 数值范围限制 */
#define MPP_RANGE_LIMIT(v, a, b) do{ \
    if (v < a) v=a; \
    if (v > b) v=b; \
}while(0)

/* VI设备属性配置 */
typedef struct tagMppViDevAttr_S
{
    //VI_DEV          ViDevId;        /* VI设备ID */
    //VI_DEV_ATTR_S   stViDevAttr;    /* VI设备属性 */
} MPP_VI_DEV_ATTR_S;

/* VI通道属性配置 */
typedef struct tagMppViChnAttr_S
{
    //VI_DEV          ViDevId;        /* VI设备ID */
    //VI_CHN          ViChnId;        /* VI通道ID */
    //VI_CHN_ATTR_S   stViChnAttr;    /* VI通道属性 */
} MPP_VI_CHN_ATTR_S;

/* VI属性配置信息 */
typedef struct tagMppViAttrInfo_S
{
    uint32              u32DevNum;      /* VI设备数目 */
    uint32              u32ChnNum;      /* VI通道数目 */
    MPP_VI_DEV_ATTR_S   astDevAttr[VIM_MAX_DEV_NUM];    /* VI设备属性列表 */
    MPP_VI_CHN_ATTR_S   astChnAttr[VIM_MAX_CHN_NUM];    /* VI通道属性列表 */
} MPP_VI_ATTR_INFO_S;

/* 视频输入模块控制信息 */
typedef struct tagViInfo_S
{
    uint32              u32Fps;         /* 视频帧率 */
    uint32              u32ChnNum;      /* 视频源通道数目 */
    SEN_TYPE_E          enSenChipType;  /* 前端sensor芯片类型 */
    VIDEO_MODE_EE       enVideoMode[MEDIA_MAX_CHN];    /* 通道视频制式 */
    WDR_MODE_EE         enSysWDRMode;   /* WDR模式 */
    VI_USERPIC_ATTR_S   enUserPic[4];       /* 插入用户图片信息 */
    uint32              u32TID;         /* ISP线程ID */
    SV_BOOL             bPlayback;
    uint8               u8ViewMode;       /* View模式标志 */
} MPP_VI_INFO_S;

#define print_ViChnAttr(stViChnAttr) \
{ \
	print_level(SV_INFO, "node:%s width:%d height:%d\n" \
				"enPixFmt:%d, u32BufCnt:%d, enBufType:%d, enWorkMode:%d\n", \
				stViChnAttr.pcVideoNode, stViChnAttr.u32Width, stViChnAttr.u32Height, \
				stViChnAttr.enPixFmt,stViChnAttr.u32BufCnt,stViChnAttr.enBufType,stViChnAttr.enWorkMode); \
}

MPP_VI_INFO_S m_stViInfo = {0};         /* 视频输入控制信息 */

MPP_PHY_CHN g_astViPhyChn[VIM_MAX_CHN_NUM] = {0};   /* 逻辑通道对应的物理通道索引表 */

/******************************************************************************
 * 函数功能: 获取VI属性配置信息
 * 输入参数: enSenChipType --- sensor类型
             enVideoMode --- 视频制式
 * 输出参数: pstViAttrInfo --- VI配置属性参数
 * 返回值  :
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_GetAttrCfg(TypeMode_S *stTypeMode, MPP_VI_ATTR_INFO_S *pstViAttrInfo)
{
    RK_S32 s32Ret = 0, i;
    uint32 u32DevNum = 1;
    uint32 u32ChnNum = 1;

    if (NULL == pstViAttrInfo)
    {
        return ERR_NULL_PTR;
    }

    if (stTypeMode->enSenChipType >= SEN_TYPE_BUTT || stTypeMode->enVideoMode >= VIDEO_MODE_BUTTE || stTypeMode->enSysWDRMode >= WDR_MODE_BUTTT)
    {
        return ERR_ILLEGAL_PARAM;
    }

    pstViAttrInfo->u32DevNum = u32DevNum;
    pstViAttrInfo->u32ChnNum = u32DevNum;

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置MIPI接口工作参数
 * 输入参数: enSenType --- sensor类型
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_MIPI_SetParam(SEN_TYPE_E enSenType, WDR_MODE_EE enWDR_MODE)
{
    return SV_SUCCESS;
}

void * mpp_vi_ISP_Body(void *pvArg)
{
    return NULL;
}

/******************************************************************************
 * 函数功能: 将ISP由彩色切换到黑白
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_Color2GreyEnable()
{
    sint32 s32Ret;
    VI_PIPE ViPipe = 0;

    s32Ret = RK_ISP_SET_GrayMode(ViPipe, 2);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "RK_ISP_SET_GrayMode[%d] failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 将ISP由黑白切换到彩色
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_Color2GreyDisable()
{
    sint32 s32Ret;
    VI_PIPE ViPipe = 0;

    s32Ret = RK_ISP_SET_GrayMode(ViPipe, 1);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vi_Color2GreyDisable failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
    return SV_SUCCESS;
}

sint32 mpp_vi_SetFps(uint32 u32Fps)
{
    sint32 s32Ret;
    VI_PIPE ViPipe = 0;
#if ((BOARD == BOARD_DMS31V2) || (BOARD == BOARD_ADA32V2) || (BOARD == BOARD_ADA32IR) \
    || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))

    s32Ret = RK_ISP_SetFrameRate(ViPipe, u32Fps);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_ISP_SetFrameRate failed! [err=%#x]\n", s32Ret);
        RK_ISP_Stop(ViPipe);
        return s32Ret;
    }
    m_stViInfo.u32Fps = u32Fps;
#endif
    return SV_SUCCESS;
}

uint32 mpp_vi_GetFps(uint32 ViPipe)
{
    uint32 u32Fps = 30;
#if ((BOARD == BOARD_DMS31V2) || (BOARD == BOARD_ADA32V2) || (BOARD == BOARD_ADA32IR) \
    || BOARD == BOARD_ADA47V1 || BOARD == BOARD_ADA900V1 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    u32Fps = m_stViInfo.u32Fps;
#else
    switch(m_stViInfo.enVideoMode[ViPipe]){
        case VIDEO_MODE_720P25:
        case VIDEO_MODE_1080P25:
            u32Fps = 25;
            break;
        case VIDEO_MODE_720P30:
        case VIDEO_MODE_1080P30:
            u32Fps = 30;
            break;
        default:
            u32Fps = 30;
            break;
    }
#endif
    return u32Fps;
}

char *mpp_vi_Get_ISP_PATH(SEN_TYPE_E enSenType, char *pszIqfilesPath, SV_BOOL bRemoveFishEye, SV_BOOL bRefSceneEnable)
{
    char *pIspPath = NULL;
    RK_CHAR *pszSensor = NULL;

    switch(enSenType)
    {
        case SEN_TYPE_GC2053:
            pszSensor = "sensor_gc2053";
            break;
        case SEN_TYPE_GC2093:
            pszSensor = "sensor_gc2093";
            break;
        case SEN_TYPE_IMX415:
            pszSensor = "sensor_imx415";
            break;
        case SEN_TYPE_OS05A20:
            pszSensor = "sensor_os05a20";
            break;
        case SEN_TYPE_OV9281:
            pszSensor = "sensor_ov9281";
            break;
        default:
            return SV_FAILURE;
    }

#if (BOARD == BOARD_DMS31V2)
    sprintf(pszIqfilesPath, "/etc/scene_auto/%s", pszSensor);
    if (pszSensor == "sensor_gc2053")
    {
        if (BOARD_DMS31V2_V2 == BOARD_GetVersion())
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/DMS685", pszSensor);
        }
        else if (bRefSceneEnable)
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/refScene", pszSensor);
        }
    }
#elif (BOARD_SUB == BOARD_ADA46V1)
    if (BOARD_IsHardware(BOARD_S_ADA46V1_FRONT))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/1M78", pszSensor);
    }
    else
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s", pszSensor);
    }
#elif (BOARD == BOARD_ADA32V2 || BOARD == BOARD_HDW845V1 || (BOARD == BOARD_ADA32C4))
    if (BOARD_IsADA38_R159())
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/1M78/fisheye", pszSensor);
    }
    else if (BOARD_IsADA32IRCUT() || (BOARD_ADA32V2_V2 == BOARD_GetVersion() && BOARD_IsNotCustomer(BOARD_C_ADA32V2_R151)))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/IR", pszSensor);
    }
    else if(BOARD_IsSVersion(BOARD_S_6M))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/6M", pszSensor);
    }
    else if(BOARD_IsSVersion(BOARD_S_2M3))
    {
    
#if (BOARD == BOARD_HDW845V1)
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/2M3", pszSensor);
#else
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/2M3/fisheye", pszSensor);
#endif

    }
    else if(BOARD_IsSVersion(BOARD_S_1M99))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/1M99/fisheye", pszSensor);
    }
    else if(BOARD_IsSVersion(BOARD_S_1M45))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/1M45/fisheye", pszSensor);
    }
    else if(BOARD_IsSVersion(BOARD_S_1M78))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/1M78/fisheye", pszSensor);
    }
    else if(BOARD_IsSVersion(BOARD_S_3M6))
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/3M6/fisheye", pszSensor);
    }
    else
    {
    
#if (BOARD == BOARD_HDW845V1)
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/2M3", pszSensor);
#else
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/2M3/fisheye", pszSensor);
#endif

    }
#if 0
    if (bRemoveFishEye && (BOARD_IsSVersion(BOARD_S_1M45) || BOARD_IsSVersion(BOARD_S_1M99)))
    {
        char tmpIqfilesPath[128];
        strcpy(tmpIqfilesPath, pszIqfilesPath);
        sprintf(pszIqfilesPath, "%s/fisheye", tmpIqfilesPath);
    }
#endif
    if (BOARD_IsCustomer(BOARD_C_ADA32V2_111119) && BOARD_IsSVersion(BOARD_S_2M3))
    {
        char szTmpIqfilesPath[128];
        strcpy(szTmpIqfilesPath, pszIqfilesPath);
        sprintf(pszIqfilesPath, "%s/fisheye", szTmpIqfilesPath);
    }

#if 0
    print_level(SV_INFO, "bRemoveFishEye=%d, BOARD=%d, Version=%d\n", bRemoveFishEye, BOARD == BOARD_ADA32V2, BOARD_IsSVersion(BOARD_S_2M3));
    if (bRemoveFishEye && BOARD == BOARD_ADA32V2 && BOARD_IsSVersion(BOARD_S_2M3))
    {
        char tmpIqfilesPath[128];
        strcpy(tmpIqfilesPath, pszIqfilesPath);
        sprintf(pszIqfilesPath, "%s/fisheye", tmpIqfilesPath);
    }
#endif
    print_level(SV_INFO, "bRemoveFishEye=%d, BOARD=%d, Version=%d\n", bRemoveFishEye, BOARD == BOARD_ADA32V2, BOARD_IsSVersion(BOARD_S_2M3));

#elif (BOARD == BOARD_ADA47V1)
    if (SEN_TYPE_IMX415 == enSenType)
    {
        sprintf(pszIqfilesPath, "/etc/scene_auto/%s/AF8MP5X", pszSensor);
    }
    else
    {
        if (BOARD_IsSVersion(BOARD_S_ADA47V1_H_6M) ||
            BOARD_IsSVersion(BOARD_S_ADA47V1_G_6M))
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/6M_940IRFIL", pszSensor);
        }
        else if(BOARD_IsSVersion(BOARD_S_ADA47V1_C_2M8))
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/2M8_IRCUT", pszSensor);
        }
        else if(BOARD_IsSVersion(BOARD_S_ADA47V1_C_3M6))
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/3M6_IRCUT", pszSensor);
        }
        else if(BOARD_IsSVersion(BOARD_S_ADA47V1_C_6M))
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s/6M_IRCUT", pszSensor);
        }
        else
        {
            sprintf(pszIqfilesPath, "/etc/scene_auto/%s", pszSensor);
        }
    }
#elif (BOARD == BOARD_ADA32IR)

#if (MOUDLETYPE == MOUDLETYPE_TC933)
    sprintf(pszIqfilesPath, "/etc/scene_auto/%s/TC933/6M_640IRFIL", pszSensor);
    print_level(SV_ERROR, "This device is TC933");
#elif (MOUDLETYPE == MOUDLETYPE_TC639_T2)
    sprintf(pszIqfilesPath, "/etc/scene_auto/%s/TC933/6M_640IRFIL", pszSensor);
    print_level(SV_ERROR, "This device is TC639");
#elif (MOUDLETYPE == MOUDLETYPE_TC639_T3)
    sprintf(pszIqfilesPath, "/etc/scene_auto/%s/TC639/8M_640IRFIL", pszSensor);
    print_level(SV_ERROR, "This device is TC639");
#endif

#elif (BOARD == BOARD_ADA900V1)
    sprintf(pszIqfilesPath, "/etc/scene_auto/%s", pszSensor);
#endif

    return SV_SUCCESS;
}

static int mpp_vi_GetTemperature(void)
{
    sint32 s32ret;
    int fd;
    char buffer[20];
    int temperature = 0;

    fd = open("/sys/class/thermal/thermal_zone0/temp", O_RDONLY);
    if (fd < 0) {
        print_level(SV_ERROR, "filp_open temp failed. \n");
        return SV_FAILURE;
    }

    memset(buffer, 0, sizeof(buffer));
    s32ret = read(fd, buffer, sizeof(buffer));
    if (s32ret < 0) {
        print_level(SV_ERROR, "read temp failed. [%d]\n" ,s32ret);
        return SV_FAILURE;
    }

    temperature = atoi(buffer);
    close(fd);

    return temperature;
}

// 设备首次开机使用时默认是在低温模式
sint32 mpp_vi_GetFlag(uint32_t *pu32Flag)
{
    FILE *file;                       // 定义文件指针
    char *path    = "/var/highTemp";  // 文件路径
    char *buffer  = "0";              // 用于存储读取的内容
    char c8Temp = 0;

    if (NULL == pu32Flag)
    {
        return SV_FAILURE;
    }

    file = fopen(path, "r");
    if (file == NULL)
    {
        file = fopen(path, "w+");
        if (file == NULL)
        {
            print_level(SV_ERROR, "open fail...\n");
            return SV_FAILURE;
        }
        else
        {
            size_t len = fwrite(buffer, sizeof(char), 1, file);
            if (len <= 0)
            {
                print_level(SV_INFO, "write file fail...\n");
                fclose(file);
                return SV_FAILURE;
            }
        }
    }
    else
    {
        c8Temp = fgetc(file);

        if (c8Temp == EOF) {
            printf("File empty...\n");
        } else {
            printf("data: '%c' (ASCII: %d)\n", c8Temp, c8Temp);
        }

        *pu32Flag = c8Temp - '0';
    }

    fclose(file);

    return SV_SUCCESS;
}

sint32 mpp_vi_SetFlag(int32_t s32Flag)
{
    FILE *file;                        // 定义文件指针
    char path[]    = "/var/highTemp";  // 文件路径
    char buffer[]  = "0";              // 用于存储读取的内容

    if (0 == s32Flag || 1 == s32Flag)
    {
        // OK
    }
    else
    {
        print_level(SV_ERROR, "The parameter passed in can only be 0 or 1...\n");
        return SV_FAILURE;
    }

    file = fopen(path, "w");
    if (file == NULL)
    {
        return SV_FAILURE;
    }
    else
    {
        sprintf(buffer, "%d", s32Flag);
        size_t len = fwrite(buffer, sizeof(char), strlen(buffer), file);
        if (len <= 0)
        {
            print_level(SV_INFO, "File write fail...\n");
        }

    }

    fclose(file);

    return SV_SUCCESS;
}

void * mpp_vi_GetTemp_Body(void *pvArg)
{
    sint32 s32Ret, s32temp = 0;
    VI_PIPE ViPipe = 0;
    VI_CHN ViChnId = 0;
    bool bRun = 1;
    uint16 u16tempFlag = 0;
    static uint16 u16oldFlag = 0;
    int i;
    RK_BOOL bMultictx = RK_FALSE;
    RK_CHAR szIqfilesPath[256] = "/etc/scene_auto/sensor_gc2093/IR";
    VI_CHN_ATTR_S *pstViChnAttr = (VI_CHN_ATTR_S *) pvArg;
    VI_CHN_ATTR_S stViChnAttr;
    memcpy(&stViChnAttr, pstViChnAttr, sizeof(VI_CHN_ATTR_S));

    uint32_t u32TemperatureValid = 0;

    sleep_ms(3000);
    mpp_vi_GetFlag(&u32TemperatureValid);
    print_level(SV_INFO, "1. u32TempValid = %d...\n", u32TemperatureValid);

    while(bRun)
    {
        s32temp = mpp_vi_GetTemperature();
        print_level(SV_DEBUG, "temperature = [%d]\n" ,s32temp);

        // 高温1: 高温上升重启，关闭HDR; 低温0: 低温下降重启，开启HDR; 切换工作状态，exit
        if ( (s32temp > GC2093_HIGH_TEMP_THRES) && 0 == (u32TemperatureValid) )
        {
            // 开启高温模式，关闭HDR; 低温切高温模式
            print_level(SV_INFO, "switch to high model.............................\n");
            mpp_vi_SetFlag(1);
            exit(0);
        }
        else if( (s32temp < GC2093_LOW_TEMP_THRES) && 1 == (u32TemperatureValid) )
        {
            // 开启低温模式，开启HDR; 高温切低温模式
            mpp_vi_SetFlag(0);
            print_level(SV_INFO, "switch to low model.............................\n");
            exit(0);
        }
        else
        {
            print_level(SV_INFO, "Current temperature state = %d...\n", u32TemperatureValid);
        }

        sleep_ms(500);
    }
    return NULL;
}


/******************************************************************************
 * 函数功能: 启动ISP图像参数自动调节模块
 * 输入参数: enSenType --- sensor类型
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_ISP_Start(SEN_TYPE_E enSenType, WDR_MODE_EE enWDRMode, uint32 u32Framerate, SV_BOOL bRemovedFishEye, SV_BOOL bRefSceneEnable)
{
    VI_PIPE ViPipe = 0;
    sint32 s32Ret;
    sint32 s32Chn = 0;
    RK_CHAR *pszSensor = NULL;
    RK_CHAR szIqfilesPath[256] = {0};
    RK_BOOL bMultictx = RK_FALSE;
    rk_aiq_working_mode_t hdr_mode = RK_AIQ_WORKING_MODE_NORMAL;
    uint32_t u32TemperatureValid = 0;

    if (enSenType >= SEN_TYPE_BUTT
        || (SEN_TYPE_GC2053 != enSenType && SEN_TYPE_GC2093 != enSenType
            && SEN_TYPE_IMX415 != enSenType && SEN_TYPE_OS05A20 != enSenType && SEN_TYPE_OV9281 != enSenType))
    {
        return ERR_ILLEGAL_PARAM;
    }

    switch (enSenType)
    {
        case SEN_TYPE_GC2053:
        case SEN_TYPE_IMX415:
        case SEN_TYPE_OV9281:
            hdr_mode = RK_AIQ_WORKING_MODE_NORMAL;
            break;
        case SEN_TYPE_GC2093:
        case SEN_TYPE_OS05A20:
            hdr_mode = RK_AIQ_WORKING_MODE_ISP_HDR2;
            break;
    }

    if (BOARD_IsSVersion(BOARD_S_K_2M3))      // 宽温版本取消HDR
    {
        mpp_vi_GetFlag(&u32TemperatureValid);
        if (1 == u32TemperatureValid)
        {
            hdr_mode = RK_AIQ_WORKING_MODE_NORMAL;
        }
    }

    print_level(SV_INFO, "bRemovedFishEye:%d\n", bRemovedFishEye);
    s32Ret = mpp_vi_Get_ISP_PATH(enSenType, szIqfilesPath, bRemovedFishEye, bRefSceneEnable);
    if (s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "mpp_vi_Get_ISP_PATH failed! [err=%d]\n", s32Ret);
        return s32Ret;
    }
    else
    {
        print_level(SV_INFO, "szIqfilesPath=%s\n", szIqfilesPath);
    }

#if ((BOARD == BOARD_ADA47V1))
    RK_ISP_Stop(ViPipe);
    sleep_ms(500);
#endif
    s32Ret = RK_ISP_Init(ViPipe, hdr_mode, bMultictx, szIqfilesPath);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_ISP_Init failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }
    print_level(SV_INFO, "bRemoveFishEye=%d, BOARD=%d, Version=%d\n", bRemovedFishEye, BOARD == BOARD_ADA32V2, BOARD_IsSVersion(BOARD_S_2M3));
#if (BOARD == BOARD_ADA32V2)
    {        
        s32Ret = mpp_vi_SetFecEn(s32Chn,bRemovedFishEye);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "SetFecen failed!\n");
        }
    }
#endif
#if (BOARD == BOARD_ADA47V1)
    print_level(SV_INFO, "==> RK_ISP_SetFrameRate\n");
    sleep_ms(500);
#endif
    s32Ret = RK_ISP_SetFrameRate(ViPipe, u32Framerate);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_ISP_SetFrameRate failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

#if (BOARD == BOARD_ADA47V1)
    print_level(SV_INFO, "==> RK_ISP_Run\n");
    sleep_ms(500);
#endif

    /* 解决A38夜视上电出现瞬间偏紫问题 */
    if (BOARD_IsADA32IRCUT() || BOARD_ADA32V2_V2 == BOARD_GetVersion())
    {
        s32Ret = RK_ISP_SET_GrayMode(ViPipe, 2);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RK_ISP_SET_GrayMode[%d] failed! [err=%d]\n", s32Ret);
            return s32Ret;
        }
    }

    s32Ret = RK_ISP_Run(ViPipe);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_ISP_Run failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

    /* 打印ISP信息 */
    DUMP_ISP_S stDumpIsp;
    strcpy(stDumpIsp.iqPath, szIqfilesPath);
    dump_SetIspInfo(&stDumpIsp);


    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 停止ISP图像参数自动调节模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_ISP_Stop()
{
    VI_PIPE ViPipe = 0;
    sint32 s32Ret;
    s32Ret = RK_ISP_Stop(ViPipe);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_ISP_Stop failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

    return SV_SUCCESS;
}

#if 1
int getCamFmt(struct rkmodule_vc_fmt_info *fmt)
{
    int cnt = 0;
    struct rkmodule_vc_hotplug_info status;

    int fd = open("/dev/v4l-subdev6", O_RDWR, 0);
    if(fd > 0)
    {
        ioctl(fd, RKMODULE_GET_VC_FMT_INFO, fmt);

        for(int i=0; i<4; i++)
        {
            ioctl(fd, RKMODULE_GET_VC_HOTPLUG_INFO, &status);
            if(((status.detect_status >> (i*2)) & 0x03) == 1)
            {
                cnt++;
                if(cnt > 10)
                {
                    print_level(SV_ERROR, "AD unstable status, after try cnt=%d !!!!!!!!!!!!!!!!!!!!!!!!!\n", cnt);
                    break;
                }
                sleep_ms(100);
                continue;
            }
            break;
        }

        close(fd);
        return 0;
    }

    print_level(SV_ERROR, "getCamFmt failed\n");
    return -1;
}
#endif
/******************************************************************************
 * 函数功能: ViewMode处理函数
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 ViewMode_Handle(void* ppbuf, uint8 u8Mode)
{
    rga_buffer_t src;
    rga_buffer_t dst;
    unsigned char* uchrDstBuf = NULL;
    im_rect rect;
    IM_STATUS status;
    double dfx, dfy;
    uint32 u32Width;
    uint32 u32Height;

    if(u8Mode == VI_NORMAL_VIEW)
    {
        u32Width = NORMALVIEW_WIDTH;
        u32Height = NORMALVIEW_HEIGHT;
        rect.x = (1920 - u32Width) / 2;
        rect.y = (1080 - u32Height) / 2;
    }
    else if(u8Mode == VI_TOP_VIEW)
    {
        u32Width = TOPVIEW_WIDTH;
        u32Height = TOPVIEW_HEIGHT;
        rect.x = (1920 - u32Width) / 2;
        rect.y = 1080 - u32Height;
    }
    else if(u8Mode == VI_PD_VIEW)
    {
        u32Width = PDVIEW_WIDTH;
        u32Height = PDVIEW_HEIGHT;
        rect.x = (1920 - u32Width) / 2;
        rect.y = 1080 - u32Height;
    }

    dfx = (double)1920/u32Width;
    dfy = (double)1080/u32Height;
    rect.height = u32Height;
    rect.width = u32Width;
    int dst_buf_size = u32Height * u32Width * 1.5;

    src = wrapbuffer_virtualaddr(ppbuf, 1920, 1080, RK_FORMAT_YCbCr_420_SP);

    uchrDstBuf = (unsigned char*)malloc(dst_buf_size);
    if(uchrDstBuf == NULL)
    {
        print_level(SV_ERROR, "alloc uchrDstBuf failed!\n");
        return SV_FAILURE;
    }

    dst = wrapbuffer_virtualaddr(uchrDstBuf, u32Width, u32Height, RK_FORMAT_YCbCr_420_SP);

    status = imcrop(src, dst, rect);

    status = imresize(dst, src, dfx, dfy);

    free(uchrDstBuf);

    return SV_SUCCESS;
}
/******************************************************************************
 * 函数功能: 获取TopView按键状态函数
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
SV_BOOL bTopViewDetection()
{
    sint32 s32Ret = 0;
    uint8 u8Value = 1;
    SV_BOOL bTopView;

    if(m_stViInfo.u8ViewMode == VI_TOP_VIEW)
    {
        bTopView = SV_TRUE;
    }
    else
    {
        bTopView = SV_FALSE;
    }

    s32Ret = BOARD_RK_GetGPIO(TOPVIEW_BANK, TOPVIEW_PIN, &u8Value);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "Get Alarm in GPIO STATE failed!\n");
    }

    if (u8Value == 0)
    {
        bTopView = !bTopView;
        print_level(SV_INFO, "TopView mode switched to %s.\n", bTopView ? "ON" : "OFF");
    }

    return bTopView;
}
/******************************************************************************
 * 函数功能: ViewMode模式body函数
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
void * mpp_ViewMode_Body(void *pvArg)
{
    sint32 s32Ret = 0;
    bool bRun = 1;
    uint8 u8Mode;
    uint8 oldmode;
    RK_BOOL bTopMode = RK_FALSE;
    RK_BOOL bMultictx = RK_FALSE;
    RK_CHAR szIqfilesPath[256] = "/etc/scene_auto/sensor_gc2053/IR/gc2053_YT-RV1109-2-V1_40IR-2MP-F20.xml";
    RK_CHAR tmIqfilesPath[256] = "/etc/scene_auto/sensor_gc2053/IR/gc2053_YT-RV1109-2-V1_40IR-2MP-F20.xml";
    RK_CHAR* IqfilesPath;
    PD_RESULT_S stPdResults = {0};
#if (BOARD == BOARD_ADA32V2)
    while(bRun)
    {
        u8Mode = VI_NORMAL_VIEW;
        bTopMode = bTopViewDetection();
        if(bTopMode)
        {
            u8Mode = VI_TOP_VIEW;
        }

        s32Ret = mcu_GetPdResults(&stPdResults);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "mcu_GetPdResults failed. [err=%#x]\n", s32Ret);
        }

        if(stPdResults.s32RedRoiNum)
        {
            u8Mode = VI_PD_VIEW;
        }

        m_stViInfo.u8ViewMode = u8Mode;
        if(u8Mode != oldmode)
        {
            if(u8Mode == VI_TOP_VIEW)
            {
                print_level(SV_DEBUG, "Top View Mode Turn on\n");
                IqfilesPath = tmIqfilesPath;
            }
            else if(u8Mode == VI_NORMAL_VIEW)
            {
                print_level(SV_DEBUG, "Normal View Mode Turn on\n");
                IqfilesPath = szIqfilesPath;
            }
            else if(u8Mode == VI_PD_VIEW)
            {
                print_level(SV_DEBUG, "Pd View Mode Turn on\n");
                IqfilesPath = szIqfilesPath;
            }

            s32Ret = RK_ISP_UpdateIq(0, IqfilesPath);
            if(s32Ret != SV_SUCCESS)
            {
                print_level(SV_ERROR, "Change Iqfile failed!\n");
            }

            oldmode = u8Mode;
            sleep_ms(1000);
        }
    }
#endif
}

/******************************************************************************
 * 函数功能: 初始化VI模块
 * 输入参数: pstViConf --- 视频输入配置信息 u32ChnNum: [1, VIM_MAX_CHN_NUM]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             ERR_NULL_PTR - 参数指针为NULL
             ERR_ILLEGAL_PARAM - 参数非法
             ERR_MEDIA_NOT_DISABLE - 设备已被使能
             ERR_SYS_NOTREADY - 系统未初始化
             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_Init(MPP_VI_CONF_S *pstViConf)
{
    RK_S32 s32Ret = 0;
    pthread_t thread;

    RK_CHAR node[][32] = {"rkispp_scale0", "rkispp_scale1", "rkispp_scale2","rkispp_m_bypass"};
    VI_PIPE ViPipe = 0;
    VI_CHN ViChnId = 0;
    VI_CHN_ATTR_S stViChnAttr;
    pthread_t ViewMode;

    if (NULL == pstViConf)
    {
        return ERR_NULL_PTR;
    }

    if (0 == pstViConf->u32ChnNum || pstViConf->u32ChnNum > VIM_MAX_CHN_NUM || pstViConf->stTypeMode.enSenChipType >= SEN_TYPE_BUTT)
    {
        return ERR_ILLEGAL_PARAM;
    }

    s32Ret = mpp_vi_ISP_Start(pstViConf->stTypeMode.enSenChipType, 0, pstViConf->u32Fps, pstViConf->bRemoveFishEye, pstViConf->bRefScene);
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vi_ISP_Start failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }

    print_level(SV_INFO, "==>\n");
    for(int i=0; i<pstViConf->u32ChnNum; i++)
    {
reclye:
        ViChnId = i;
        stViChnAttr.pcVideoNode = node[i];
        stViChnAttr.u32BufCnt = 3;
        if (SEN_TYPE_IMX415 == pstViConf->stTypeMode.enSenChipType)
        {
            stViChnAttr.u32Width = 3840;
            stViChnAttr.u32Height = 2160;
        }
        else if (SEN_TYPE_OS05A20 == pstViConf->stTypeMode.enSenChipType)
        {
            stViChnAttr.u32Width = 2688;
            stViChnAttr.u32Height = 1944;
        }
        else if (SEN_TYPE_OV9281 == pstViConf->stTypeMode.enSenChipType)
        {
            stViChnAttr.u32Width = 1280;
            stViChnAttr.u32Height = 800;
        }
        else
        {
            stViChnAttr.u32Width = 1920;
            stViChnAttr.u32Height = 1080;
        }

        stViChnAttr.enPixFmt = IMAGE_TYPE_NV12;
#if (BOARD == BOARD_ADA47V1)
        stViChnAttr.enBufType = VI_CHN_BUF_TYPE_MMAP;
#else
        stViChnAttr.enBufType = VI_CHN_BUF_TYPE_DMA;
#endif
        stViChnAttr.enWorkMode = VI_WORK_MODE_NORMAL;
        print_ViChnAttr(stViChnAttr);
        s32Ret = RK_MPI_VI_SetChnAttr(ViPipe, ViChnId, &stViChnAttr);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VI_SetChnAttr failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }

        s32Ret = RK_MPI_VI_EnableChn(ViPipe, ViChnId);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VI_EnableChn failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }

        s32Ret = RK_MPI_VI_StartStream(ViPipe, ViChnId);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VI_EnableChn failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }

        g_astViPhyChn[i].DevId = 0;
        g_astViPhyChn[i].ChnId = i;

        m_stViInfo.enVideoMode[i] = pstViConf->stTypeMode.enVideoMode;

#if (BOARD == BOARD_DMS31V2 || BOARD == BOARD_ADA32V2 || BOARD == BOARD_ADA32C4)
        if(i == 0)
        {
            i = 3;
            goto reclye;
        }
#endif
    }

    print_level(SV_INFO, "<==\n");
    m_stViInfo.u32ChnNum = pstViConf->u32ChnNum;
    m_stViInfo.u32Fps = pstViConf->u32Fps;
    m_stViInfo.enSenChipType = pstViConf->stTypeMode.enSenChipType;

#if (BOARD == BOARD_ADA32V2)
    if(BOARD_IsCustomer(BOARD_C_ADA32V2_EXHIBITION_E))
    {
        s32Ret = pthread_create(&ViewMode, NULL, mpp_ViewMode_Body, pstViConf);
        if(SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "TopMode_body init failed! [err=%#x]\n", s32Ret);
        }
    }

    if (BOARD_IsSVersion(BOARD_S_K_2M3))        /* sensor 2093 监测温度，动态设置hdr模式 */
    {
        s32Ret = pthread_create(&thread, NULL, mpp_vi_GetTemp_Body, &stViChnAttr);
        if (SV_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "pthread_create for ISP failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }
    }

#endif
    return SV_SUCCESS;
}



/******************************************************************************
 * 函数功能: 去初始化VI模块
 * 输入参数:
 * 输出参数:
 * 返回值  :
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_Fini()
{
    RK_S32 s32Ret = 0;
    VI_PIPE ViPipe = 0;
    VI_CHN ViChnId = 0;
    for (int i = 0; i < m_stViInfo.u32ChnNum; i++)
    {
        ViChnId = i;
        print_level(SV_INFO, "RK_MPI_VI_DisableChn[%d] start\n", ViChnId);
        s32Ret = RK_MPI_VI_DisableChn(ViPipe, ViChnId);
        if(RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_VI_DisableChn failed! [err=%#x]\n", s32Ret);
            return s32Ret;
        }
        print_level(SV_INFO, "RK_MPI_VI_DisableChn[%d] succeed\n", ViChnId);
    }

    print_level(SV_INFO, "mpp_vi_ISP stop\n", ViChnId);
    s32Ret = mpp_vi_ISP_Stop();
    if(RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vi_ISP failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }
    print_level(SV_INFO, "mpp_vi_ISP succeed\n", ViChnId);

    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 设置通道画面是否使能鱼眼校正
 * 输入参数: s32Chn --- 通道号
             bFECEnable --- 是否鱼眼校正
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_SetFecEn(sint32 s32Chn, SV_BOOL bFECEnable)
{
    sint32 s32Ret = 0;
#if (BOARD == BOARD_ADA32V2)
    s32Ret = RK_ISP_SetFecEn(s32Chn, bFECEnable);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_vi_SetFecEn failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }
#endif
        return SV_SUCCESS;

}

/******************************************************************************
 * 函数功能: 设置通道画面是否镜像或反转
 * 输入参数: s32Chn --- 通道号
             bMirror --- 是否水平翻转
             bFlip --- 是否垂直翻转
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_SetChnMirrorFlip(sint32 s32Chn, SV_BOOL bMirror, SV_BOOL bFlip)
{
    sint32 s32Ret = 0;
    VI_CHN ViChn = 0;
    VI_PIPE ViPipe = 0;
    static SV_BOOL bSet = SV_FALSE;
    static SV_BOOL bMirrorNow = SV_FALSE, bFlipNow = SV_FALSE;
    uint8 u8Cmd[256] = {0};

    if (s32Chn < 0 || s32Chn > VIM_MAX_CHN_NUM)
    {
        return ERR_INVALID_CHNID;
    }

    if (m_stViInfo.enSenChipType == SEN_TYPE_GC2053 || m_stViInfo.enSenChipType == SEN_TYPE_GC2093)
    {
        bMirror = !bMirror;
        bFlip = !bFlip;
    }

#if ((BOARD == BOARD_DMS31V2) || (BOARD == BOARD_ADA32V2) || BOARD == BOARD_ADA32IR  || (BOARD == BOARD_HDW845V1) || (BOARD == BOARD_ADA47V1) || (BOARD == BOARD_ADA32C4))
    if (!bSet || bMirror != bMirrorNow || bFlip != bFlipNow)
    {
        print_level(SV_INFO, "set mirror=%d, flip=%d\n", bMirror, bFlip);

        #if 0
        RK_ISP_SET_mirror(ViChn, ((bFlip) << 1) + !bMirror);     /* 连续配置两次才生效，不配置两遍和延时的话，会跑不起来 */
        sleep_ms(100);
        s32Ret = RK_ISP_SET_mirror(ViChn, (bFlip << 1) + bMirror);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RK_ISP_SET_mirror failed! [err=0x%x]!\n", s32Ret);
            return s32Ret;
        }
        #endif

        //2093使用RK_ISP_SET_mirror设置有概率失败，改为直接使用v4l2设置。镜原像、翻转要分开设置
        sprintf(u8Cmd, "v4l2-ctl --set-ctrl=horizontal_flip=%d -d /dev/v4l-subdev3", bMirror);
        print_level(SV_INFO, "000 u8Cmd=%s\n", u8Cmd);
        SAFE_System(u8Cmd,2000);

        sleep_ms(50);

        sprintf(u8Cmd, "v4l2-ctl --set-ctrl=vertical_flip=%d -d /dev/v4l-subdev3", bFlip);
        SAFE_System(u8Cmd,2000);
        print_level(SV_INFO, "111 u8Cmd=%s\n", u8Cmd);

        //sleep_ms(50);
        bSet = SV_TRUE;
        bMirrorNow = bMirror;
        bFlipNow = bFlip;
    }
#endif

    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置图像参数
 * 输入参数: u8Brightness --- 亮度 [0-100]
             u8Contrast --- 对比度 [0-100]
             u8Saturation --- 饱和度 [0-100]
             u8Sharpness --- 锐度 [0-100]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_SetImageParam(uint8 u8Brightness, uint8 u8Contrast, uint8 u8Saturation, uint8 u8Sharpness)
{
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 获取图像参数
 * 输入参数: 无
 * 输出参数: u8Brightness --- 亮度 [0-100]
             u8Contrast --- 对比度 [0-100]
             u8Saturation --- 饱和度 [0-100]
             u8Sharpness --- 锐度 [0-100]
 * 返回值  : SV_SUCCESS - 成功
             SV_FAILURE - 失败
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_vi_GetImageParam(uint8 *u8Brightness, uint8 *u8Contrast, uint8 *u8Saturation, uint8 *u8Sharpness)
{
    return SV_SUCCESS;
}

sint32 mpp_vi_SetLscAttr(uint32 IspDev, uint32 u32ISO)
{
    return SV_SUCCESS;
}

sint32 mpp_vi_RenewAttr(VIDEO_MODE_EE *pnewVideoMode)
{
    return SV_SUCCESS;
}

sint32 mpp_vi_SetUserPic(sint32 s32Chn, char *pUserPicPath)
{
    sint32 s32Ret;
    MPP_GUI_IMAGE_S stUserImage = {0};

    if (s32Chn > VIM_MAX_CHN_NUM || s32Chn < 0)
    {
        return ERR_ILLEGAL_PARAM;
    }

    if(pUserPicPath == NULL)
    {
        pUserPicPath = "/var/user.jpeg";
    }

    stUserImage.format = MPP_GUI_FMT_YUV_420SP;
    s32Ret = MPP_GUI_LOAD_JPEG(&stUserImage, pUserPicPath);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "MPP_GUI_LOAD_JPEG %s fail!\n", pUserPicPath);
        return s32Ret;
    }


    if(!m_stViInfo.enUserPic[s32Chn].pvPicPtr)
    {
        free(m_stViInfo.enUserPic[s32Chn].pvPicPtr);
    }

    m_stViInfo.enUserPic[s32Chn].enPixFmt = IMAGE_TYPE_NV12;
    m_stViInfo.enUserPic[s32Chn].pvPicPtr = stUserImage.pbmp;
    m_stViInfo.enUserPic[s32Chn].u32Width = stUserImage.Width;
    m_stViInfo.enUserPic[s32Chn].u32Height = stUserImage.Height;

    return SV_SUCCESS;
}

sint32 mpp_vi_EnableUserPic(sint32 s32Chn)
{
    sint32 s32Ret;
    VI_USERPIC_ATTR_S stUserPicAttr = {0};

    stUserPicAttr.enPixFmt =  m_stViInfo.enUserPic[s32Chn].enPixFmt;
    stUserPicAttr.u32Width =  m_stViInfo.enUserPic[s32Chn].u32Width;
    stUserPicAttr.u32Height = m_stViInfo.enUserPic[s32Chn].u32Height;
    stUserPicAttr.pvPicPtr  = m_stViInfo.enUserPic[s32Chn].pvPicPtr;

    s32Ret = RK_MPI_VI_SetUserPic(s32Chn, &stUserPicAttr);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_VI_SetUserPic fail! [err=%d]\n", s32Ret);
        return s32Ret;
    }


    s32Ret = RK_MPI_VI_EnableUserPic(s32Chn);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_VI_EnableUserPic fail! [err=%d]\n", s32Ret);
        return s32Ret;
    }
    return SV_SUCCESS;
}

sint32 mpp_vi_DisableUserPic(sint32 s32Chn)
{
    sint32 s32Ret;

    VI_USERPIC_ATTR_S stUserPicAttr = {0};

    stUserPicAttr.enPixFmt =  m_stViInfo.enUserPic[s32Chn].enPixFmt;
    stUserPicAttr.u32Width =  0;
    stUserPicAttr.u32Height = 0;
    stUserPicAttr.pvPicPtr  = NULL;
    //s32Ret = RK_MPI_VI_SetUserPic(s32Chn, &stUserPicAttr);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_VI_SetUserPic fail! [err=%d]\n", s32Ret);
        return s32Ret;
    }

    s32Ret = RK_MPI_VI_DisableUserPic(s32Chn);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_VI_DisableUserPic fail! [err=%d]\n", s32Ret);
        return s32Ret;
    }
    return SV_SUCCESS;
}

sint32 mpp_vi_GetFrame(sint32 s32Chn, sint32 s32VpssChn, void **ppvBuf)
{
    sint32 s32Ret = 0;
    void *szMB;
    void *pbmp;
    MB_IMAGE_INFO_S image_info;
    sint32 rchannel = 0;

    if(ppvBuf == NULL)
    {
        return ERR_NULL_PTR;
    }

    szMB = RK_MPI_SYS_GetMediaBuffer(RK_ID_VI, s32VpssChn, 200);
    if (szMB == RK_NULL)
    {
        print_level(SV_ERROR, "RK_MPI_SYS_GetMediaBuffer [%d %d] fail\n", s32Chn, s32VpssChn);
        return SV_FAILURE;
    }

    s32Ret = RK_MPI_MB_GetImageInfo(szMB, &image_info);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_MB_GetImageInfo fail! [err=%d]\n", s32Ret);
        RK_MPI_MB_ReleaseBuffer(szMB);
        return SV_FAILURE;
    }

    pbmp = RK_MPI_MB_GetPtr(szMB);
    if(pbmp == NULL)
    {
        print_level(SV_ERROR, "RK_MPI_MB_GetPtr fail\n");
        return SV_FAILURE;
    }

    if(BOARD_IsCustomer(BOARD_C_ADA32V2_EXHIBITION_E))
    {
        s32Ret = ViewMode_Handle(pbmp, m_stViInfo.u8ViewMode);
        if(s32Ret != SV_SUCCESS)
        {
            print_level(SV_ERROR, "RGA handle failed!\n");
        }
    }

    if (m_stViInfo.bPlayback)
    {
        void *mb_vdec = NULL;
        mpp_vdec_GetFrame(&mb_vdec);
        if (NULL != mb_vdec)
        {
           //RK_MPI_MB_BeginCPUAccess(mb, RK_FALSE);
           memcpy(pbmp, mb_vdec, mpp_vdec_GetSize(mb_vdec));
           //RK_MPI_MB_EndCPUAccess(mb, RK_FALSE);
           mpp_vdec_ReleaseFrame(&mb_vdec);
        }
        else
        {
            print_level(SV_WARN, "mb_vdec is null!\n");
        }
    }

    s32Ret = mpp_vosd_internal_callback(s32Chn, s32VpssChn, pbmp, image_info.u32Width, image_info.u32Height);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_WARN, "mpp_vosd_callback fail\n");
    }

    s32Ret = mpp_vosd_external_callback(s32Chn, s32VpssChn, pbmp, image_info.u32Width, image_info.u32Height);
    if(s32Ret != SV_SUCCESS)
    {
        print_level(SV_WARN, "mpp_vosd_callback fail\n");
    }

    // OSD处理完成后
    RK_MPI_MB_BeginCPUAccess(szMB, RK_FALSE);
    RK_MPI_MB_EndCPUAccess(szMB, RK_FALSE);

    *ppvBuf = szMB;
    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 释放VPSS通道数据
 * 输入参数: s32Chn --- 编码通道号 [0, MPP_VPSS_CHN_BUTT)
             ppvBuf --- 数据缓存指针
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
 sint32 mpp_vi_ReleaseFrame(void **ppvBuf)
{
    sint32 s32Ret = 0;
    void *szMB;
    if(ppvBuf == NULL)
    {
        return SV_SUCCESS;
    }

    if(*ppvBuf == NULL)
    {
        return SV_SUCCESS;
    }

    s32Ret = RK_MPI_MB_ReleaseBuffer(*ppvBuf);
    if(s32Ret != RK_SUCCESS)
    {
        print_level(SV_ERROR, "RK_MPI_MB_ReleaseBuffer failed. [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    *ppvBuf = NULL;
    return SV_SUCCESS;
}

sint32 mpp_vi_SetPlayback(SV_BOOL bPlayback)
{
    m_stViInfo.bPlayback = bPlayback;
    return SV_SUCCESS;
}



