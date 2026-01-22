/******************************************************************************
Copyright (C) 2018-2019 广州敏视数码科技有限公司版权所有.

文件名：mpp_aio.c

作者: 许家铭    版本: v1.0.0(初始版本号)   日期: 2021-04-26

文件功能描述: 封装RK MPP音频输入模块功能

其他: // 其他内容说明

版本: v1.0.0(最新版本号)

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
#include <pthread.h>
#include <errno.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/ioctl.h>

#include "print.h"
#include "common.h"
#include "safefunc.h"
#include "rkmedia_api.h"
#include "media.h"
#include "mpp_com.h"
#include "mpp_aio.h"

#define VQEFILE "/usr/share/rkap_3a/para/16k/RKAP_3A_Para.bin"

MPP_PHY_CHN g_astAiPhyChn[MPP_AIO_MAX_CHN_NUM] = {0};       /* 逻辑通道对应的物理通道索引表 */
MPP_AIO_CONF_S m_stAiConf = {0};
MPP_AO_CONF_S m_stAoConf = {0};
int g_aoVolume[22];

/******************************************************************************
 * 函数功能: 初始化AI模块
 * 输入参数: pstAiConf --- 音频输入配置参数
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_ai_Init(MPP_AIO_CONF_S *pstAiConf)
{
#if (BOARD == BOARD_ADA900V1 || BOARD == BOARD_ADA47V1)
    RK_S32 s32Ret = 0, i;
    AI_CHN AiChn = 0;
    AI_CHN_ATTR_S stAioAttr;
    RK_U32 u32Samplerate;
    AI_TALKVQE_CONFIG_S stAITalkVqeConfig = {0};
    RK_CHAR *pDeviceName = "default";

    if (NULL == pstAiConf)
    {
        return ERR_NULL_PTR;
    }

    if (0 == pstAiConf->u32ChnNum || pstAiConf->u32ChnNum > MPP_AIO_MAX_CHN_NUM || pstAiConf->enSampleRate >= MPP_AUDIO_SAMPLE_RATE_BUTT)
    {
        return ERR_ILLEGAL_PARAM;
    }
/*
    switch (pstAiConf->enSampleRate)
    {
        print_level(SV_WARN, "pstAiConf->enSampleRate = %d\n", pstAiConf->enSampleRate);
        case MPP_AUDIO_SAMPLE_RATE_8K:
            u32Samplerate = 8000;
            break;

        case MPP_AUDIO_SAMPLE_RATE_16K:
            u32Samplerate = 16000;
            break;

        case MPP_AUDIO_SAMPLE_RATE_32K:
            u32Samplerate = 32000;
            break;

        default: return ERR_ILLEGAL_PARAM;
    }
*/
    u32Samplerate = 16000;
    
    stAioAttr.pcAudioNode = pDeviceName;
    stAioAttr.u32SampleRate = u32Samplerate;
    stAioAttr.enSampleFormat = RK_SAMPLE_FMT_S16;    
    stAioAttr.u32NbSamples = 320;
    stAioAttr.u32Channels = 1;//pstAiConf->u32ChnNum;
    stAioAttr.enAiLayout = AI_LAYOUT_MIC_REF;    

    for (i = 0; i < pstAiConf->u32ChnNum; i++)
    {
        AiChn = i;
        s32Ret = RK_MPI_AI_SetChnAttr(AiChn, &stAioAttr);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_SetChnAttr failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }

        s32Ret = RK_MPI_AI_EnableChn(AiChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_EnableChn failed! [err=%d]\n", s32Ret);
            return SV_FAILURE;
        }

        g_astAiPhyChn[i].DevId = 0;
        g_astAiPhyChn[i].ChnId = AiChn;

        s32Ret = RK_MPI_AI_DisableVqe(AiChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_DisableVqe failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        
        stAITalkVqeConfig.u32OpenMask = AI_TALKVQE_MASK_AEC | AI_TALKVQE_MASK_ANR | AI_TALKVQE_MASK_AGC;        
        stAITalkVqeConfig.s32FrameSample = 256;//stAioAttr.u32NbSamples;
        stAITalkVqeConfig.s32WorkSampleRate = stAioAttr.u32SampleRate;
        strcpy(stAITalkVqeConfig.aParamFilePath, VQEFILE);
        
        s32Ret = RK_MPI_AI_SetTalkVqeAttr(AiChn, &stAITalkVqeConfig);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_SetTalkVqeAttr failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }

        s32Ret = RK_MPI_AI_EnableVqe(AiChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_EnableVqe failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
        
    }     

#if (BOARD == BOARD_ADA47V1)
    SAFE_System("i2cset -f -y 0 0x20 0x40 0x00", NORMAL_WAIT_TIME);
    sleep_ms(100);
    SAFE_System("i2cset -f -y 0 0x20 0x40 0xa5", NORMAL_WAIT_TIME);
    sleep_ms(100);
#endif

    s32Ret = mpp_aio_SetVolume(0, pstAiConf->u32Volume);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_aio_SetVolume failed! [err=%#x]\n", s32Ret);
        return s32Ret;
    }
    
    s32Ret = mpp_aio_SetMute(0, !pstAiConf->bAudioEnable);
    if (SV_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "mpp_aio_SetMute failed! [err=%#x]\n", s32Ret);
    }
    
    m_stAiConf = *pstAiConf;
#endif    
    return SV_SUCCESS;
}


/******************************************************************************
 * 函数功能: 去初始化AI模块
 * 输入参数: 无
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_ai_Fini()
{
#if (BOARD == BOARD_ADA900V1 || BOARD == BOARD_ADA47V1)
    RK_S32 s32Ret = 0, i;
    AI_CHN AiChn = 0;
          
    for (i = 0; i < m_stAiConf.u32ChnNum; i++)
    {
        AiChn = i;

        s32Ret = RK_MPI_AI_DisableVqe(AiChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_DisableVqe failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }
    
        s32Ret = RK_MPI_AI_DisableChn(AiChn);
        if (RK_SUCCESS != s32Ret)
        {
            print_level(SV_ERROR, "RK_MPI_AI_DisableChn failed! [err=%#x]\n", s32Ret);
            return SV_FAILURE;
        }

        g_astAiPhyChn[i].DevId = 0;
        g_astAiPhyChn[i].ChnId = 0;
    }
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 初始化AO
 * 输入参数: pstAiConf --- 音频输入配置参数
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

             SV_FAILURE - 其它错误
 * 注意    : 无
 *****************************************************************************/
sint32 mpp_ao_Init(MPP_AO_CONF_S * pstAoConf)
{
    int i;
    sint32 s32Ret;
    RK_U32 u32ChannelNum = 2;
    RK_U32 u32Samplerate = 48000;
    RK_U32 u32NbSamples = 960;
    RK_CHAR *pDeviceName = "default";
    AO_CHN_ATTR_S stAoAttr;
    //RK_S32 s32Volume = pstAoConf->u32Volume * 10 / 3;
    RK_S32 s32Volume = pstAoConf->u32Volume * 4;

    MPP_CHN_S AoChn;
    AoChn.enModId = RK_ID_AO;
    AoChn.s32ChnId = 0;

    stAoAttr.u32Channels = u32ChannelNum;
    stAoAttr.u32SampleRate = u32Samplerate;
    stAoAttr.u32NbSamples = u32NbSamples;
    stAoAttr.pcAudioNode = pDeviceName;
    stAoAttr.enSampleFormat = RK_SAMPLE_FMT_S16;    

    s32Ret = RK_MPI_AO_SetChnAttr(AoChn.s32ChnId, &stAoAttr);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_AO_SetChnAttr failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }
    s32Ret = RK_MPI_AO_EnableChn(AoChn.s32ChnId);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_AO_EnableChn failed! [err=%d]\n", s32Ret);
        return SV_FAILURE;
    }

    RK_S32 s32CurrentVolmue = 0;
    s32Ret = RK_MPI_AO_GetVolume(0, &s32CurrentVolmue);
    if (s32Ret) {
        printf("Get Volume(before) failed! ret=%d\n", s32Ret);
        return -1;
    }
    print_level(SV_WARN, "#Before Volume set, volume=%d\n", s32CurrentVolmue);

    s32Ret = RK_MPI_AO_SetVolume(0, s32Volume);
    if (s32Ret) {
        printf("Set Volume failed! ret=%d\n", s32Ret);
        return -1;
    }

    s32CurrentVolmue = 0;
    s32Ret = RK_MPI_AO_GetVolume(0, &s32CurrentVolmue);
    if (s32Ret) {
        printf("Get Volume(after) failed! ret=%d\n", s32Ret);
        return -1;
    }
    print_level(SV_WARN, "#After Volume set, volume=%d\n", s32CurrentVolmue);
        
#if 0//(BOARD == BOARD_ADA47V1)
    for (i = 0; i < 22; i++)
    {
        //21 to 0
        //03 0F 1B 27 33 3F 4B 57 63 6F 7B 87 93 9F AB B7 C3 CF DB E7 F3 FF
        g_aoVolume[21 - i] = i * 12 + 3;
    }

    mpp_ao_SetVolume(0, pstAoConf->u32Volume);
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置音频通道音频大小
 * 输入参数: s32Chn --- 编码通道号
             u32Volume --- 音量值 [1,30]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

 * 注意    : 
 *****************************************************************************/
sint32 mpp_aio_SetVolume(sint32 s32Chn, uint32 u32Volume)
{
#if (BOARD == BOARD_ADA900V1 || BOARD == BOARD_ADA47V1)
    sint32 s32Ret = 0;

    if (u32Volume < 1 || u32Volume > 30)
    {
        return ERR_ILLEGAL_PARAM;
    }

    u32Volume = u32Volume * 10 / 3;//音量范围[0,100]
    
    s32Ret = RK_MPI_AI_SetVolume(s32Chn, u32Volume);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_AI_SetVolume failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    m_stAiConf.u32Volume = u32Volume;
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置音频采样率
 * 输入参数: s32Chn --- 编码通道号
             enSampleRate --- 音频采样率
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

 * 注意    : 
 *****************************************************************************/
sint32 mpp_aio_SetSampleRate(sint32 s32Chn, MPP_AUDIO_SAMPLE_RATE_E enSampleRate)
{
#if (BOARD == BOARD_ADA900V1 || BOARD == BOARD_ADA47V1)
    if (m_stAiConf.enSampleRate != enSampleRate)
    {
        mpp_ai_Fini();
        m_stAiConf.enSampleRate = enSampleRate;
        mpp_ai_Init(&m_stAiConf);
    }
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置音频通道为静音
 * 输入参数: s32Chn --- 编码通道号
             bEnable --- 是否使能静音
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

 * 注意    : 
 *****************************************************************************/
sint32 mpp_aio_SetMute(sint32 s32Chn, SV_BOOL bEnable)
{
#if 0
    sint32 s32Ret = 0;
    sint32 fd = -1;
    uint32 mute_ctrl = 0;
    
    fd = open("/dev/acodec", O_RDWR);
    if (fd  < 0)
    {
        print_level(SV_ERROR, "open /dev/acodec failed. [err: %s]\n", strerror(errno));
        return SV_FAILURE;
    }

    mute_ctrl = bEnable ? 0x1 : 0x0;
    s32Ret = ioctl(fd, ACODEC_SET_MICL_MUTE, &mute_ctrl);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "set left chn mute failed.\n");
        close(fd);
        return HI_FAILURE;
    }

    s32Ret = ioctl(fd, ACODEC_SET_MICR_MUTE, &mute_ctrl);
    if (0 != s32Ret)
    {
        print_level(SV_ERROR, "set right chn mute failed.\n");
        close(fd);
        return HI_FAILURE;
    }
    
    close(fd);
#endif
    return SV_SUCCESS;
}

/******************************************************************************
 * 函数功能: 设置输出音量大小
 * 输入参数: s32Chn --- 编码通道号
             u32Volume --- 音量值 [1,30]
 * 输出参数: 无
 * 返回值  : SV_SUCCESS - 成功

 * 注意    : 
 *****************************************************************************/
sint32 mpp_ao_SetVolume(sint32 s32Chn, uint32 u32Volume)
{
    int i, ret;
    uint32 u32SetVol;
    char * szSetVol[64] = {0};
    
#if 0//(BOARD == BOARD_ADA47V1)
    sint32 s32Ret = 0;

    if (u32Volume < 1 || u32Volume > 22)
    {
        return ERR_ILLEGAL_PARAM;
    }

    print_level(SV_DEBUG, "u32Volume = %d.\n", u32Volume);
    u32SetVol = g_aoVolume[u32Volume - 1];
    sprintf(szSetVol, "i2cset -f -y 0 0x20 0x31 0x%02x", u32SetVol);
    ret = SAFE_System(szSetVol, NORMAL_WAIT_TIME);
    if (0 != ret)
    {
        print_level(SV_ERROR, "cmd: %s failed. [err=%d]\n", szSetVol, ret);
        return SV_FAILURE;
    }

    sprintf(szSetVol, "i2cset -f -y 0 0x20 0x32 0x%02x", u32SetVol);
    ret = SAFE_System(szSetVol, NORMAL_WAIT_TIME);
    if (0 != ret)
    {
        print_level(SV_ERROR, "cmd: %s failed. [err=%d]\n", szSetVol, ret);
        return SV_FAILURE;
    }

    m_stAoConf.u32Volume = u32SetVol;
#else
    sint32 s32Ret = 0;

    if (u32Volume < 1 || u32Volume > 30)
    {
        return ERR_ILLEGAL_PARAM;
    }

    print_level(SV_DEBUG, "u32Volume = %d.\n", u32Volume);

    //u32Volume = u32Volume * 10 / 3;//音量范围[0,100]
    u32Volume = u32Volume * 4;//音量范围[4,88]
    
    s32Ret = RK_MPI_AO_SetVolume(s32Chn, u32Volume);
    if (RK_SUCCESS != s32Ret)
    {
        print_level(SV_ERROR, "RK_MPI_AI_SetVolume failed! [err=%#x]\n", s32Ret);
        return SV_FAILURE;
    }

    m_stAoConf.u32Volume = u32Volume;
#endif
    return SV_SUCCESS;
}

