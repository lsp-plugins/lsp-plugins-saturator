/*
 * Copyright (C) 2026 Linux Studio Plugins Project <https://lsp-plug.in/>
 *           (C) 2026 Vladimir Sadovnikov <sadko4u@gmail.com>
 *
 * This file is part of lsp-plugins-saturator
 * Created on: 19 Apr 2026 г.
 *
 * lsp-plugins-saturator is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * lsp-plugins-saturator is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with lsp-plugins-saturator. If not, see <https://www.gnu.org/licenses/>.
 */

#include <lsp-plug.in/common/alloc.h>
#include <lsp-plug.in/common/debug.h>
#include <lsp-plug.in/dsp/dsp.h>
#include <lsp-plug.in/dsp-units/units.h>
#include <lsp-plug.in/plug-fw/meta/func.h>
#include <lsp-plug.in/shared/debug.h>
#include <lsp-plug.in/stdlib/math.h>

#include <private/plugins/saturator.h>

namespace lsp
{
    namespace plugins
    {
        /* The size of temporary buffer for audio processing */
        static constexpr size_t BUFFER_SIZE                 = 0x200;
        static constexpr size_t STAGE_BUFFER_SIZE           = 0x200;

        // Tone stack limits
        static constexpr float DC_BLOCK_FREQUENCY           = 20.0f;
        static constexpr float MAX_ANTI_ALIASING_FREQUENCY  = 16000.0f;
        static constexpr float NYQUIST_SCALER               = 5.0f / 6.0f;

        // Non-tunable tone stack parameters
        static constexpr float QUALITY                      = 0.5f;

        // EQ filters indexes
        static constexpr size_t IDX_ANTIAL 					= 0;
        static constexpr size_t IDX_DC_BLOCK 				= 1;
        static constexpr size_t IDX_SUB_BASS 				= 2;
        static constexpr size_t IDX_BASS 					= 3;
        static constexpr size_t IDX_MID 					= 4;
        static constexpr size_t IDX_HIGH 					= 5;
        static constexpr size_t IDX_PRESENCE 				= 6;
        static constexpr size_t IDX_AIR 					= 7;
        static constexpr size_t N_FILTERS                   = 8;

        //---------------------------------------------------------------------
        // Plugin factory
        static const meta::plugin_t *plugins[] =
        {
            &meta::saturator_mono,
            &meta::saturator_stereo,
            &meta::saturator_lr,
        };

        typedef struct plugin_settings_t
        {
            const meta::plugin_t   *metadata;
            uint8_t                 stages;
        } plugin_settings_t;

        static const plugin_settings_t plugin_settings[] =
        {
            {&meta::saturator_mono,     meta::saturator::MAX_STAGES   },
            {&meta::saturator_stereo,   meta::saturator::MAX_STAGES   },
            {&meta::saturator_lr,       meta::saturator::MAX_STAGES   },

            { NULL, 0 }
        };

        static plug::Module *plugin_factory(const meta::plugin_t *meta)
        {
            for (const plugin_settings_t *s = plugin_settings; s->metadata != NULL; ++s)
                if (s->metadata == meta)
                    return new saturator(s->metadata, s->stages);

            return NULL;
        }

//        static void check_for_bad_values(const float *buf, size_t count)
//        {
//            for (size_t i=0; i<count; ++i)
//            {
//                const float s       = buf[i];
//                if (isnan(s))
//                {
//                    lsp_trace("debug - nan");
//                    break;
//                }
//                else if (isinf(s))
//                {
//                    lsp_trace("debug - inf");
//                    break;
//                }
//                else if (fabsf(s) > 1e+10f)
//                {
//                    lsp_trace("debug - too big");
//                    break;
//                }
//            }
//        }

        static plug::Factory factory(plugin_factory, plugins, 2);

        //---------------------------------------------------------------------
        // Implementation
        saturator::saturator(const meta::plugin_t *meta, size_t stages):
            Module(meta)
        {
            // Compute the number of audio channels by the number of inputs
            nChannels = 0;
            for (const meta::port_t *p = meta->ports; p->id != NULL; ++p)
                if (meta::is_audio_in_port(p))
                    ++nChannels;

            // Initialize other parameters
            nSampleRate         = 0;
//            nFilters            = N_FILTERS;
            nStages             = stages;
            vChannels           = NULL;
            vBuffer             = NULL;
            vStageOut           = NULL;
            vOSBuffer           = NULL;
            vOSStageOut         = NULL;
            vOSStageShaperOut   = NULL;
            vOSStageBuffer      = NULL;
            vOSStageAccBuffer   = NULL;
            vDisplayAbscissa    = NULL;

            pBypass             = NULL;
            pStageSel           = NULL;
            pComment            = NULL;

//            vFreqs          = vfreqs;

            pData               = NULL;
        }

        saturator::~saturator()
        {
            do_destroy();
        }

        void saturator::init_tone_stack(tone_stack_t *stack)
        {
        	stack->sSubBass.nEQIndex	= IDX_SUB_BASS;
            stack->sSubBass.fLow    	= meta::saturator::SUB_BASS_MIN;
            stack->sSubBass.fHigh   	= meta::saturator::SUB_BASS_MAX;

            stack->sBass.nEQIndex		= IDX_BASS;
            stack->sBass.fLow       	= meta::saturator::BASS_MIN;
            stack->sBass.fHigh      	= meta::saturator::BASS_MAX;

            stack->sMid.nEQIndex		= IDX_MID;
            stack->sMid.fLow        	= meta::saturator::MID_MIN;
            stack->sMid.fHigh       	= meta::saturator::MID_MAX;

            stack->sHigh.nEQIndex		= IDX_HIGH;
            stack->sHigh.fLow       	= meta::saturator::HIGH_MIN;
            stack->sHigh.fHigh      	= meta::saturator::HIGH_MAX;

            stack->sPresence.nEQIndex	= IDX_PRESENCE;
            stack->sPresence.fLow   	= meta::saturator::PRESENCE_MIN;
            stack->sPresence.fHigh  	= meta::saturator::PRESENCE_MAX;

            stack->sAir.nEQIndex		= IDX_AIR;
            stack->sAir.fLow        	= meta::saturator::AIR_MIN;
            stack->sAir.fHigh       	= meta::saturator::AIR_MAX;
        }

        void saturator::init(plug::IWrapper *wrapper, plug::IPort **ports)
        {
            // Call parent class for initialization
            Module::init(wrapper, ports);

            // Calculate the number of bytes to allocate

            // We have 2x audio buffer for processing:
            const size_t szof_buf           = BUFFER_SIZE * sizeof(float);
            const size_t szof_bufs          = 2 * szof_buf;
            // Then, we have 2x audio buffer for oversampled data.
            const size_t szof_osbuf         = szof_buf * meta::saturator::SAT_OVS_MAX;
            const size_t szof_osbufs        = 2 * szof_osbuf;
            // Then, we have 3x audio buffer for temporary saturator stage processing:
            const size_t szof_stage_buf     = STAGE_BUFFER_SIZE * sizeof(float);
            const size_t szof_stage_bufs    = 3 * szof_stage_buf;
            // In total
            const size_t szos_all_bufs      = szof_bufs + szof_osbufs + szof_stage_bufs;

            // We have nChannels `channel_t` objects:
            const size_t szof_channels      = align_size(sizeof(channel_t) * nChannels, OPTIMAL_ALIGN);
            /** In each channel we have multiple Tone stacks, each containing a vBands array of nBands stack bands.
             *  We have:
             *  1x Top level pre tone stack
             *  1x Top level post tone stack
             *  1x tone stack in each saturator stage, nStages stages in total.
             *  Each channel has saturation stages.
             *  Therefore:
             */
//            const size_t szof_eq_bands      = align_size(sizeof(eq_band_t) * nBands, OPTIMAL_ALIGN);
//            const size_t szof_ch_eqs        = (2 + nStages) * szof_eq_bands;
//            const size_t szof_eqs           = szof_ch_eqs * nChannels;
            // We have nStages saturation stages per channel
            const size_t szof_stage_array   = align_size(sizeof(stage_t) * nStages, OPTIMAL_ALIGN);
            const size_t szof_stages        = szof_stage_array * nChannels;
            // Each stage has a tone stack, each channel has an array of stages
            const size_t szof_tone_stack    = align_size(sizeof(tone_stack_t) * nStages, OPTIMAL_ALIGN);
            const size_t szof_tone_stacks   = szof_tone_stack * nChannels;

            // We have 1x vDisplayOrdinate buffer per stage and nStages stages per channel, plus 1x vDisplayAbscissa for the entire plugin.
            const size_t szof_display_buf   = meta::saturator::MESH_SIZE * sizeof(float);
            const size_t szof_display_bufs  = (nChannels * nStages + 1) * szof_display_buf;

//            /** Each `ch_state_stage_t` object has:
//             * 1x vfPV_pre_eq_pGain vector of nBands float
//             * 1x vfPV_pre_eq_pSolo vector of nBands float
//             * 1x vfPV_pre_eq_pMute vector of nBands float
//             * 1x vfPV_pre_eq_pEnable vector of nBands float
//             * 1x vfPV_post_eq_pGain vector of nBands float
//             * 1x vfPV_post_eq_pSolo vector of nBands float
//             * 1x vfPV_post_eq_pMute vector of nBands float
//             * 1x vfPV_post_eq_pEnable vector of nBands float
//             *
//             * So, 8 arrays of nBands floats per `ch_state_stage_t` object.
//             * We have a `ch_state_stage_t` object per channel. So:
//             */
//            const size_t szof_stage_array   = nBands * sizeof(float);

            // In total:
            const size_t alloc =
                    szos_all_bufs +         // All audio buffers
                    szof_channels +     // Top level channel size
//                    szof_eqs +          // Size of all EQ bands
                    szof_stages +       // Size of all nonlinear stages
                    szof_tone_stacks +   // Size of all tone stacks
                    szof_display_bufs;

            // Allocate memory-aligned data
            uint8_t *ptr = alloc_aligned<uint8_t>(pData, alloc, OPTIMAL_ALIGN);
            if (ptr == NULL)
                return;
            lsp_guard_assert(uint8_t * const save = ptr);

            // Assign all resources
            vChannels = advance_ptr_bytes<channel_t>(ptr, szof_channels);

            for (size_t i=0; i < nChannels; ++i)
            {
                channel_t *c = &vChannels[i];

                c->sBypass.construct();

//                c->sPreStack.vBands = advance_ptr_bytes<eq_band_t>(ptr, szof_eq_bands);
                c->sPreStack.sEQ.construct();
                c->sPreStack.sEQ.init(N_FILTERS, meta::saturator::FFT_RANK);
                c->sPreStack.sEQ.set_mode(dspu::EQM_IIR);

                c->sOversampler.sOvs.construct();
                c->sOversampler.sOvs.init();

                c->vStages = advance_ptr_bytes<stage_t>(ptr, szof_stage_array);
                for (size_t s=0; s<nStages; ++s)
                {
                    c->vStages[s].sBypass.construct();

                    c->vStages[s].sShaper.sShaper.construct();

//                    c->vStages[s].sToneStack.vBands = advance_ptr_bytes<eq_band_t>(ptr, szof_eq_bands);
                    c->vStages[s].sToneStack.sEQ.construct();
                    c->vStages[s].sToneStack.sEQ.init(N_FILTERS, meta::saturator::FFT_RANK);
                    c->vStages[s].sToneStack.sEQ.set_mode(dspu::EQM_IIR);
                }

//                c->sPostStack.vBands = advance_ptr_bytes<eq_band_t>(ptr, szof_eq_bands);
                c->sPostStack.sEQ.construct();
                c->sPostStack.sEQ.init(N_FILTERS, meta::saturator::FFT_RANK);
                c->sPostStack.sEQ.set_mode(dspu::EQM_IIR);

//                c->sStateStage.vfPV_pre_eq_pGain        = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_pre_eq_pSolo        = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_pre_eq_pMute        = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_pre_eq_pEnable      = advance_ptr_bytes<float>(ptr, szof_stage_array);
//
//                c->sStateStage.vfPV_post_eq_pGain       = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_post_eq_pSolo       = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_post_eq_pMute       = advance_ptr_bytes<float>(ptr, szof_stage_array);
//                c->sStateStage.vfPV_post_eq_pEnable     = advance_ptr_bytes<float>(ptr, szof_stage_array);
//
//                // Only now we are ready to initialize the stage. Allocation must happen first.
                init_state_stage(c);

                c->pIn                  = NULL;
                c->pOut                 = NULL;
            }

            vBuffer                 = advance_ptr_bytes<float>(ptr, szof_buf);
            vStageOut               = advance_ptr_bytes<float>(ptr, szof_buf);

            vOSBuffer               = advance_ptr_bytes<float>(ptr, szof_osbuf);
            vOSStageOut             = advance_ptr_bytes<float>(ptr, szof_osbuf);

            vOSStageShaperOut       = advance_ptr_bytes<float>(ptr, szof_stage_buf);
            vOSStageBuffer          = advance_ptr_bytes<float>(ptr, szof_stage_buf);
            vOSStageAccBuffer       = advance_ptr_bytes<float>(ptr, szof_stage_buf);

            vDisplayAbscissa        = advance_ptr_bytes<float>(ptr, szof_display_buf);

            for (size_t i=0; i<nChannels; ++i)
            {
                for (size_t s=0; s<nStages; ++s)
                {
                    vChannels[i].vStages[s].vDisplayOrdinate = advance_ptr_bytes<float>(ptr, szof_display_buf);
                }
            }

            // Check that allocation did not went out of bounds. There will be an error in log otherwise
            lsp_assert(ptr <= &save[alloc]);

            // Initialize values
            for (size_t i=0; i<nChannels; ++i)
            {
                channel_t *c = &vChannels[i];

                init_tone_stack(&c->sPreStack);
                init_tone_stack(&c->sPostStack);

                for (size_t s=0; s<nStages; ++s)
                {
                    stage_t* stage = &c->vStages[s];
                    init_tone_stack(&stage->sToneStack);
                }
            }

            // We put a linear ramp between -1 to 1 inside vDisplayAbscissa
            vDisplayAbscissa[0] = 0.0f;
            float scale = 2.0f / meta::saturator::MESH_SIZE;
            float bias = 0.5f * meta::saturator::MESH_SIZE;
            for (size_t n=0; n < meta::saturator::MESH_SIZE; ++n)
            {
                vDisplayAbscissa[n] = (n - bias) * scale;
            }

            // Bind ports
            lsp_trace("Binding ports");
            size_t port_id = 0;

            // Bind input audio ports
            lsp_trace("Binding input audio ports");
            for (size_t i=0; i<nChannels; ++i)
                BIND_PORT(vChannels[i].pIn);

            // Bind output audio ports
            lsp_trace("Binding output audio ports");
            for (size_t i=0; i<nChannels; ++i)
                BIND_PORT(vChannels[i].pOut);

            // Bind common ports
            lsp_trace("Binding common ports");
            BIND_PORT(pBypass);
            BIND_PORT(pStageSel);

            // Bind saturator control ports
            lsp_trace("Binding saturator control ports");
            for (size_t i=0; i<nChannels; ++i)
            {
                channel_t *c = &vChannels[i];

                BIND_PORT(c->sOversampler.pMode);

                BIND_PORT(c->pPreGain);
                BIND_PORT(c->sPreStack.sSubBass.pGain);
                BIND_PORT(c->sPreStack.sSubBass.pCenter);
                BIND_PORT(c->sPreStack.sSubBass.pEnabled);
                BIND_PORT(c->sPreStack.sBass.pGain);
                BIND_PORT(c->sPreStack.sBass.pCenter);
                BIND_PORT(c->sPreStack.sBass.pEnabled);
                BIND_PORT(c->sPreStack.sMid.pGain);
                BIND_PORT(c->sPreStack.sMid.pCenter);
                BIND_PORT(c->sPreStack.sMid.pEnabled);
                BIND_PORT(c->sPreStack.sHigh.pGain);
                BIND_PORT(c->sPreStack.sHigh.pCenter);
                BIND_PORT(c->sPreStack.sHigh.pEnabled);
                BIND_PORT(c->sPreStack.sPresence.pGain);
                BIND_PORT(c->sPreStack.sPresence.pCenter);
                BIND_PORT(c->sPreStack.sPresence.pEnabled);
                BIND_PORT(c->sPreStack.sAir.pGain);
                BIND_PORT(c->sPreStack.sAir.pCenter);
                BIND_PORT(c->sPreStack.sAir.pEnabled);

                BIND_PORT(c->pPostGain);
                BIND_PORT(c->sPostStack.sSubBass.pGain);
                BIND_PORT(c->sPostStack.sSubBass.pCenter);
                BIND_PORT(c->sPostStack.sSubBass.pEnabled);
                BIND_PORT(c->sPostStack.sBass.pGain);
                BIND_PORT(c->sPostStack.sBass.pCenter);
                BIND_PORT(c->sPostStack.sBass.pEnabled);
                BIND_PORT(c->sPostStack.sMid.pGain);
                BIND_PORT(c->sPostStack.sMid.pCenter);
                BIND_PORT(c->sPostStack.sMid.pEnabled);
                BIND_PORT(c->sPostStack.sHigh.pGain);
                BIND_PORT(c->sPostStack.sHigh.pCenter);
                BIND_PORT(c->sPostStack.sHigh.pEnabled);
                BIND_PORT(c->sPostStack.sPresence.pGain);
                BIND_PORT(c->sPostStack.sPresence.pCenter);
                BIND_PORT(c->sPostStack.sPresence.pEnabled);
                BIND_PORT(c->sPostStack.sAir.pGain);
                BIND_PORT(c->sPostStack.sAir.pCenter);
                BIND_PORT(c->sPostStack.sAir.pEnabled);

                // Stage controls
                for (size_t s=0; s<nStages; ++s)
                {
                    stage_t* stage = &c->vStages[s];

                    BIND_PORT(stage->pBypass);

                    BIND_PORT(stage->pGain);

                    BIND_PORT(stage->sToneStack.sSubBass.pGain);
                    BIND_PORT(stage->sToneStack.sSubBass.pCenter);
                    BIND_PORT(stage->sToneStack.sSubBass.pEnabled);
                    BIND_PORT(stage->sToneStack.sBass.pGain);
                    BIND_PORT(stage->sToneStack.sBass.pCenter);
                    BIND_PORT(stage->sToneStack.sBass.pEnabled);
                    BIND_PORT(stage->sToneStack.sMid.pGain);
                    BIND_PORT(stage->sToneStack.sMid.pCenter);
                    BIND_PORT(stage->sToneStack.sMid.pEnabled);
                    BIND_PORT(stage->sToneStack.sHigh.pGain);
                    BIND_PORT(stage->sToneStack.sHigh.pCenter);
                    BIND_PORT(stage->sToneStack.sHigh.pEnabled);
                    BIND_PORT(stage->sToneStack.sPresence.pGain);
                    BIND_PORT(stage->sToneStack.sPresence.pCenter);
                    BIND_PORT(stage->sToneStack.sPresence.pEnabled);
                    BIND_PORT(stage->sToneStack.sAir.pGain);
                    BIND_PORT(stage->sToneStack.sAir.pCenter);
                    BIND_PORT(stage->sToneStack.sAir.pEnabled);

                    BIND_PORT(stage->sShaper.pSlope);
                    BIND_PORT(stage->sShaper.pShape);
                    BIND_PORT(stage->sShaper.pHighLevel);
                    BIND_PORT(stage->sShaper.pLowLevel);
                    BIND_PORT(stage->sShaper.pRadius);
                    BIND_PORT(stage->sShaper.pLevels);
                    BIND_PORT(stage->sShaper.pCCompanding);
                    BIND_PORT(stage->sShaper.pQCompanding);
                    BIND_PORT(stage->sShaper.pBias);
                    BIND_PORT(stage->sShaper.pDrive);
                    BIND_PORT(stage->sShaper.pBlend);
                    BIND_PORT(stage->sShaper.pShapingFcn);
                }

                // Stage visual outs
                for (size_t s=0; s<nStages; ++s)
                {
                    stage_t* stage = &c->vStages[s];
                    BIND_PORT(stage->pMesh);
                }
            }

            BIND_PORT(pComment);
        }

        void saturator::destroy()
        {
            Module::destroy();
            do_destroy();
        }

        void saturator::do_destroy()
        {
            // Destroy channels
            if (vChannels != NULL)
            {
                for (size_t i=0; i<nChannels; ++i)
                {
                    channel_t *c = &vChannels[i];
                    c->sBypass.destroy();
                    c->sPreStack.sEQ.destroy();
                    c->sOversampler.sOvs.destroy();

                    for (size_t s=0; s<nStages; ++s)
                    {
                        c->vStages[s].sBypass.destroy();

                        c->vStages[s].sToneStack.sEQ.destroy();
//                        c->vStages[s].sToneStack.vBands = NULL;

                        c->vStages[s].sShaper.sShaper.destroy();

                        c->vStages[s].vDisplayOrdinate = NULL;
                    }
                    c->vStages = NULL;

                    c->sPostStack.sEQ.destroy();
                }
                vChannels   = NULL;
            }

            vBuffer             = NULL;
            vStageOut           = NULL;

            vOSBuffer           = NULL;
            vOSStageOut         = NULL;

            vOSStageShaperOut       = NULL;
            vOSStageBuffer      = NULL;
            vOSStageAccBuffer   = NULL;

            vDisplayAbscissa    = NULL;

            // Free previously allocated data chunk
            if (pData != NULL)
            {
                free_aligned(pData);
                pData       = NULL;
            }
        }

        void saturator::update_sample_rate(long sr)
        {
            nSampleRate = sr;

            // Update sample rate for the bypass processors
            for (size_t i=0; i<nChannels; ++i)
            {
                channel_t *c = &vChannels[i];
                c->sBypass.init(nSampleRate);

                c->sPreStack.sEQ.set_sample_rate(nSampleRate);
                configure_quality_filters(&c->sPreStack);
                configure_tone_stack(&c->sPreStack);

//                c->sOversampler.nOverSampleRate = c->sOversampler.nOversampling * nSampleRate;
                configure_oversampler(&c->sOversampler);

                for (size_t s=0; s<nStages; ++s)
                {
                    c->vStages[s].sBypass.init(c->sOversampler.nOverSampleRate);

                    c->vStages[s].sToneStack.sEQ.set_sample_rate(c->sOversampler.nOverSampleRate);
                    configure_quality_filters(&c->vStages[s].sToneStack);
                    configure_tone_stack(&c->vStages[s].sToneStack);

                    c->vStages[s].sShaper.sShaper.set_sample_rate(c->sOversampler.nOverSampleRate);
                }

                c->sPostStack.sEQ.set_sample_rate(nSampleRate);
                configure_quality_filters(&c->sPostStack);
                configure_tone_stack(&c->sPostStack);
            }
        }


        dspu::over_mode_t saturator::get_oversampler_mode(size_t portValue)
        {
            switch (portValue)
            {
                case meta::saturator::SAT_OVS_NONE:
                    return dspu::OM_NONE;
                case meta::saturator::SAT_OVS_2X:
                    return dspu::OM_LANCZOS_2X24BIT;
                case meta::saturator::SAT_OVS_3X:
                    return dspu::OM_LANCZOS_3X24BIT;
                case meta::saturator::SAT_OVS_4X:
                    return dspu::OM_LANCZOS_4X24BIT;
                case meta::saturator::SAT_OVS_6X:
                    return dspu::OM_LANCZOS_6X24BIT;
                case meta::saturator::SAT_OVS_8X:
                default:
                    return dspu::OM_LANCZOS_8X24BIT;
            }
        }

        dspu::sh_function_t saturator::get_shaping_function(size_t portValue)
        {
            switch (portValue)
            {
                case meta::saturator::SAT_SH_FCN_SINUSOIDAL:
                    return dspu::SH_FCN_SINUSOIDAL;
                case meta::saturator::SAT_SH_FCN_POLYNOMIAL:
                    return dspu::SH_FCN_POLYNOMIAL;
                case meta::saturator::SAT_SH_FCN_HYPERBOLIC:
                    return dspu::SH_FCN_HYPERBOLIC;
                case meta::saturator::SAT_SH_FCN_EXPONENTIAL:
                    return dspu::SH_FCN_EXPONENTIAL;
                case meta::saturator::SAT_SH_FCN_POWER:
                    return dspu::SH_FCN_POWER;
                case meta::saturator::SAT_SH_FCN_BILINEAR:
                    return dspu::SH_FCN_BILINEAR;
                case meta::saturator::SAT_SH_FCN_ASYMMETRIC_CLIP:
                    return dspu::SH_FCN_ASYMMETRIC_CLIP;
                case meta::saturator::SAT_SH_FCN_ASYMMETRIC_SOFTCLIP:
                    return dspu::SH_FCN_ASYMMETRIC_SOFTCLIP;
                case meta::saturator::SAT_SH_FCN_QUARTER_CIRCLE:
                    return dspu::SH_FCN_QUARTER_CIRCLE;
                case meta::saturator::SAT_SH_FCN_RECTIFIER:
                    return dspu::SH_FCN_RECTIFIER;
                case meta::saturator::SAT_SH_FCN_BITCRUSH_FLOOR:
                    return dspu::SH_FCN_BITCRUSH_FLOOR;
                case meta::saturator::SAT_SH_FCN_BITCRUSH_CEIL:
                    return dspu::SH_FCN_BITCRUSH_CEIL;
                case meta::saturator::SAT_SH_FCN_BITCRUSH_ROUND:
                    return dspu::SH_FCN_BITCRUSH_ROUND;
                case meta::saturator::SAT_SH_FCN_CONTINUOUS_A_LAW_COMPRESSION:
                    return dspu::SH_FCN_CONTINUOUS_A_LAW_COMPRESSION;
                case meta::saturator::SAT_SH_FCN_CONTINUOUS_A_LAW_EXPANSION:
                    return dspu::SH_FCN_CONTINUOUS_A_LAW_EXPANSION;
                case meta::saturator::SAT_SH_FCN_CONTINUOUS_MU_LAW_COMPRESSION:
                    return dspu::SH_FCN_CONTINUOUS_MU_LAW_COMPRESSION;
                case meta::saturator::SAT_SH_FCN_CONTINUOUS_MU_LAW_EXPANSION:
                    return dspu::SH_FCN_CONTINUOUS_MU_LAW_EXPANSION;
                case meta::saturator::SAT_SH_FCN_QUANTIZED_A_LAW_COMPRESSION:
                    return dspu::SH_FCN_QUANTIZED_A_LAW_COMPRESSION;
                case meta::saturator::SAT_SH_FCN_QUANTIZED_A_LAW_EXPANSION:
                    return dspu::SH_FCN_QUANTIZED_A_LAW_EXPANSION;
                case meta::saturator::SAT_SH_FCN_QUANTIZED_MU_LAW_COMPRESSION:
                    return dspu::SH_FCN_QUANTIZED_MU_LAW_COMPRESSION;
                case meta::saturator::SAT_SH_FCN_QUANTIZED_MU_LAW_EXPANSION:
                    return dspu::SH_FCN_QUANTIZED_MU_LAW_EXPANSION;
                case meta::saturator::SAT_SH_FCN_TAP_TUBEWARMTH:
                    return dspu::SH_FCN_TAP_TUBEWARMTH;
                default:
                    return dspu::SH_FCN_DEFAULT;
            }
        }

        void saturator::stage_split_frequencies_between_bands(stack_band_t *current, stack_band_t *next)
        {
            // Coefficient to split the two bands at the frequency equally spaced (logarithmically) between the centers.
            float coef = sqrtf(next->fCenter / current->fCenter);

            // Same as next->fCenter / coef
            float split = coef * current->fCenter;

            if (current->fHigh != split)
            {
                current->fHigh          = split;
                current->bRecompute     = true;
            }

            if (next->fLow != split)
            {
                next->fLow              = split;
                next->bRecompute        = true;
            }
        }

        void saturator::stage_split_frequencies(tone_stack_t *stack)
        {
            stack->sSubBass.fLow = meta::saturator::SUB_BASS_MIN;
            stage_split_frequencies_between_bands(&stack->sSubBass, &stack->sBass);
            stage_split_frequencies_between_bands(&stack->sBass, &stack->sMid);
            stage_split_frequencies_between_bands(&stack->sMid, &stack->sHigh);
            stage_split_frequencies_between_bands(&stack->sHigh, &stack->sPresence);
            stage_split_frequencies_between_bands(&stack->sPresence, &stack->sAir);
            stack->sAir.fHigh = meta::saturator::AIR_MAX;
        }

        void saturator::init_stack_band_state_stage(stack_band_t *band, float center, bool enable)
        {
            band->fPV_pGain     = meta::saturator::BAND_GAIN_DFL;
            band->fPV_pCenter   = center;
            band->fPV_pEnabled  = enable;
            band->bRecompute    = true;
        }

        void saturator::init_state_stage(channel_t *c)
        {
            c->fPV_pPreGain = meta::saturator::PRE_GAIN_DFL;
            init_stack_band_state_stage(&c->sPreStack.sSubBass,     meta::saturator::SUB_BASS_DFL,  meta::saturator::ENABLE_SUB_BASS);
            init_stack_band_state_stage(&c->sPreStack.sBass,        meta::saturator::BASS_DFL,      meta::saturator::ENABLE_BASS);
            init_stack_band_state_stage(&c->sPreStack.sMid,         meta::saturator::MID_DFL,       meta::saturator::ENABLE_MID);
            init_stack_band_state_stage(&c->sPreStack.sHigh,        meta::saturator::HIGH_DFL,      meta::saturator::ENABLE_HIGH);
            init_stack_band_state_stage(&c->sPreStack.sPresence,    meta::saturator::PRESENCE_DFL,  meta::saturator::ENABLE_PRESENCE);
            init_stack_band_state_stage(&c->sPreStack.sAir,         meta::saturator::AIR_DFL,       meta::saturator::ENABLE_AIR);
            stage_split_frequencies(&c->sPreStack);

            c->fPV_pPostGain = meta::saturator::POST_GAIN_DFL;
            init_stack_band_state_stage(&c->sPostStack.sSubBass,    meta::saturator::SUB_BASS_DFL,  meta::saturator::ENABLE_SUB_BASS);
            init_stack_band_state_stage(&c->sPostStack.sBass,       meta::saturator::BASS_DFL,      meta::saturator::ENABLE_BASS);
            init_stack_band_state_stage(&c->sPostStack.sMid,        meta::saturator::MID_DFL,       meta::saturator::ENABLE_MID);
            init_stack_band_state_stage(&c->sPostStack.sHigh,       meta::saturator::HIGH_DFL,      meta::saturator::ENABLE_HIGH);
            init_stack_band_state_stage(&c->sPostStack.sPresence,   meta::saturator::PRESENCE_DFL,  meta::saturator::ENABLE_PRESENCE);
            init_stack_band_state_stage(&c->sPostStack.sAir,        meta::saturator::AIR_DFL,       meta::saturator::ENABLE_AIR);
            stage_split_frequencies(&c->sPostStack);

            c->sOversampler.nPV_pMode   = meta::saturator::SAT_OVS_DFL;
            c->sOversampler.bRecompute  = true;

            for (size_t s=0; s<nStages; ++s)
            {
                stage_t* stage = &c->vStages[s];

                stage->fPV_pGain = meta::saturator::STAGE_GAIN_DFL;
                init_stack_band_state_stage(&stage->sToneStack.sSubBass,    meta::saturator::SUB_BASS_DFL,  meta::saturator::ENABLE_SUB_BASS);
                init_stack_band_state_stage(&stage->sToneStack.sBass,       meta::saturator::BASS_DFL,      meta::saturator::ENABLE_BASS);
                init_stack_band_state_stage(&stage->sToneStack.sMid,        meta::saturator::MID_DFL,       meta::saturator::ENABLE_MID);
                init_stack_band_state_stage(&stage->sToneStack.sHigh,       meta::saturator::HIGH_DFL,      meta::saturator::ENABLE_HIGH);
                init_stack_band_state_stage(&stage->sToneStack.sPresence,   meta::saturator::PRESENCE_DFL,  meta::saturator::ENABLE_PRESENCE);
                init_stack_band_state_stage(&stage->sToneStack.sAir,        meta::saturator::AIR_DFL,       meta::saturator::ENABLE_AIR);
                stage_split_frequencies(&stage->sToneStack);

//                c->vStages[s].sShaper.fPV_pPreGain      = meta::saturator::PRE_GAIN_DFL;
//                c->vStages[s].sShaper.fPV_pPostGain     = meta::saturator::POST_GAIN_DFL;
                stage->sShaper.fPV_pSlope           = meta::saturator::SLOPE_DFL;
                stage->sShaper.fPV_pShape           = meta::saturator::SHAPE_DFL;
                stage->sShaper.fPV_pHighLevel       = meta::saturator::HIGH_LEVEL_DFL;
                stage->sShaper.fPV_pLowLevel        = meta::saturator::LOW_LEVEL_DFL;
                stage->sShaper.fPV_pRadius          = meta::saturator::RADIUS_DFL;
                stage->sShaper.fPV_pLevels          = meta::saturator::LEVELS_DFL;
                stage->sShaper.fPV_pCCompanding     = meta::saturator::C_COMPANDING_DFL;
                stage->sShaper.fPV_pQCompanding     = meta::saturator::Q_COMPANDING_DFL;
                stage->sShaper.fPV_pBias            = meta::saturator::BIAS_DFL;
                stage->sShaper.fPV_pDrive           = meta::saturator::DRIVE_DFL;
                stage->sShaper.fPV_pBlend           = meta::saturator::BLEND_DFL;
                stage->sShaper.nPV_pShapingFcn      = meta::saturator::SAT_SH_FCN_DEFAULT;
                stage->sShaper.nUpdate              = 0 | UPD_SLOPE | UPD_SHAPE | UPD_HIGH_LEVEL
                                                        | UPD_LOW_LEVEL | UPD_RADIUS | UPD_LEVELS
                                                        | UPD_Q_COMPANDING | UPD_C_COMPANDING | UPD_BIAS
                                                        | UPD_DRIVE | UPD_BLEND | UPD_SHAPING_FCN;

                stage->bMeshSync                    = true;
            }
        }

        void saturator::commit_staged_state_change(channel_t *c)
        {
            c->fPreGain = c->fPV_pPreGain;
            configure_tone_stack(&c->sPreStack);

            c->fPostGain = c->fPV_pPostGain;
            configure_tone_stack(&c->sPostStack);

            configure_oversampler(&c->sOversampler);

            for (size_t s=0; s<nStages; ++s)
            {
                stage_t* stage = &c->vStages[s];

                stage->fGain = stage->fPV_pGain;
                configure_tone_stack(&stage->sToneStack);
                configure_stage(stage);
            }
        }

//        void saturator::calculate_tone_stack_bands(tone_stack_bands_t *bands, size_t samplerate)
//        {
//            float nyquist           = samplerate / 2;
//            float lowest            = MIN_BAND_FREQUENCY;
//            float highest           = lsp::lsp_min(MAX_ANTI_ALIASING_FREQUENCY, NYQUIST_SCALER * nyquist);
//
//            float exponent          = 1.0f / nBands;
//            float band_finder       = powf(highest / lowest, exponent);
//
//            bands->fBassBandLow     = lsp::lsp_min(DC_BLOCK_FREQUENCY, lowest);
//            bands->fBassBandHigh    = bands->fBassBandLow * band_finder;
//
//            bands->fMidBandLow      = bands->fBassBandHigh;
//            bands->fMidBandHigh     = bands->fMidBandLow * band_finder;
//
//            bands->fTrebleBandLow   = bands->fMidBandHigh;
//            bands->fTrebleBandHigh  = highest;
//        }

        void saturator::configure_oversampler(oversampler_t *ovs)
        {
            if (!ovs->bRecompute)
                return;

            ovs->enOverMode = get_oversampler_mode(ovs->nPV_pMode);

            ovs->sOvs.set_mode(ovs->enOverMode);
            if (ovs->sOvs.modified())
                ovs->sOvs.update_settings();

            ovs->nOversampling      = ovs->sOvs.get_oversampling();
            ovs->nOverSampleRate    = nSampleRate * ovs->nOversampling;

            ovs->bRecompute         = false;
        }

        void saturator::configure_stage(stage_t *stage)
        {
            if (stage->sShaper.nUpdate == 0)
                return;

            if (stage->sShaper.nUpdate & UPD_SLOPE)
            {
                stage->sShaper.fSlope = stage->sShaper.fPV_pSlope;
                stage->sShaper.sShaper.set_slope(stage->sShaper.fSlope);
            }

            if (stage->sShaper.nUpdate & UPD_SHAPE)
            {
                stage->sShaper.fShape = stage->sShaper.fPV_pShape;
                stage->sShaper.sShaper.set_shape(stage->sShaper.fShape);
            }

            if (stage->sShaper.nUpdate & UPD_HIGH_LEVEL)
            {
                stage->sShaper.fHighLevel = stage->sShaper.fPV_pHighLevel;
                stage->sShaper.sShaper.set_high_level(stage->sShaper.fHighLevel);
            }

            if (stage->sShaper.nUpdate & UPD_LOW_LEVEL)
            {
                stage->sShaper.fLowLevel = stage->sShaper.fPV_pLowLevel;
                stage->sShaper.sShaper.set_low_level(stage->sShaper.fLowLevel);
            }

            if (stage->sShaper.nUpdate & UPD_RADIUS)
            {
                stage->sShaper.fRadius = stage->sShaper.fPV_pRadius;
                stage->sShaper.sShaper.set_radius(stage->sShaper.fRadius);
            }

            if (stage->sShaper.nUpdate & UPD_LEVELS)
            {
                stage->sShaper.fLevels = stage->sShaper.fPV_pLevels;
                stage->sShaper.sShaper.set_levels(stage->sShaper.fLevels);
            }

            if (stage->sShaper.nUpdate & UPD_Q_COMPANDING)
            {
                stage->sShaper.fQCompanding = stage->sShaper.fPV_pQCompanding;
                stage->sShaper.sShaper.set_quantized_companding(stage->sShaper.fQCompanding);
            }

            if (stage->sShaper.nUpdate & UPD_C_COMPANDING)
            {
                stage->sShaper.fCCompanding = stage->sShaper.fPV_pCCompanding;
                stage->sShaper.sShaper.set_continuous_companding(stage->sShaper.fCCompanding);
            }

            if (stage->sShaper.nUpdate & UPD_BIAS)
            {
                stage->sShaper.fBias = stage->sShaper.fPV_pBias;
                stage->sShaper.sShaper.set_bias(stage->sShaper.fBias);
            }

            if (stage->sShaper.nUpdate & UPD_DRIVE)
            {
                stage->sShaper.fDrive = stage->sShaper.fPV_pDrive;
                stage->sShaper.sShaper.set_drive(stage->sShaper.fDrive);
            }

            if (stage->sShaper.nUpdate & UPD_BLEND)
            {
                stage->sShaper.fBlend = stage->sShaper.fPV_pBlend;
                stage->sShaper.sShaper.set_blend(stage->sShaper.fBlend);
            }

            if (stage->sShaper.nUpdate & UPD_SHAPING_FCN)
            {
                stage->sShaper.enShapingFcn = get_shaping_function(stage->sShaper.nPV_pShapingFcn);
                stage->sShaper.sShaper.set_function(stage->sShaper.enShapingFcn);
            }

            stage->sShaper.nUpdate  = 0;
            stage->bMeshSync        = true;
        }

        void saturator::configure_quality_filters(tone_stack_t *stack)
        {
            float max_freq = NYQUIST_SCALER * nSampleRate;

            // TODO: Bring back after debugging NaN issue.
            float block = lsp::lsp_min(DC_BLOCK_FREQUENCY, max_freq);
            stack->sDCBlockFP.nSlope    = 1;
            stack->sDCBlockFP.fQuality  = 0.0f; // QUALITY; // TODO: Bring back after debugging NaN issue.
            stack->sDCBlockFP.fGain     = 1.0f;
            stack->sDCBlockFP.nType     = dspu::FLT_NONE; //dspu::FLT_MT_LRX_HIPASS; // TODO: Bring back after debugging NaN issue.
            stack->sDCBlockFP.fFreq     = block;
            stack->sDCBlockFP.fFreq2    = block;
            stack->sEQ.set_params(IDX_DC_BLOCK, &stack->sDCBlockFP);

            // When the shaping function is power, this will go unstable when the shape is high enough
            float antial = lsp::lsp_min(MAX_ANTI_ALIASING_FREQUENCY, max_freq);
            stack->sAntialFP.nSlope     = 1;
            stack->sAntialFP.fQuality   = 0.0f; // QUALITY; // TODO: Bring back after debugging NaN issue.
            stack->sAntialFP.fGain      = 1.0f;
            stack->sAntialFP.nType      = dspu::FLT_BT_BWC_LOPASS;
            stack->sAntialFP.fFreq      = antial;
            stack->sAntialFP.fFreq2     = antial;
            stack->sEQ.set_params(IDX_ANTIAL, &stack->sAntialFP);
        }

        void saturator::configure_stack_band(dspu::Equalizer *eq, stack_band_t *band, filter_type_t type)
        {
        	if (!band->bRecompute)
        		return;

        	band->fGain     = band->fPV_pGain;
        	band->fCenter   = band->fPV_pCenter;
        	band->bEnabled  = band-> fPV_pEnabled >= 0.5f;

            if (!band->bEnabled)
                type = NONE;

            if (band->fLow > NYQUIST_SCALER * nSampleRate)
                type = NONE;

            if (band->fHigh > NYQUIST_SCALER * nSampleRate)
                type = NONE;

            if (band->fCenter > NYQUIST_SCALER * nSampleRate)
                type = NONE;

            band->sFP.nSlope    	= 1;
            band->sFP.fQuality  	= QUALITY;
            band->sFP.fGain     	= band->fGain;
            band->sFP.nType     	= type;

            switch (type)
            {
                case LOSHELF:
                {
                    band->sFP.fFreq     = band->fHigh;
                    band->sFP.fFreq2    = band->fHigh;
                }
                break;

                case HISHELF:
                {
                    band->sFP.fFreq     = band->fLow;
                    band->sFP.fFreq2    = band->fLow;
                }
                break;

                case LADDERPASS:
                {
                    band->sFP.fFreq     = band->fLow;
                    band->sFP.fFreq2    = band->fHigh;
                }
                break;

                default:
                case NONE:
                {
                    band->sFP.fFreq     = band->fCenter;
                    band->sFP.fFreq2    = band->fCenter;
                }
                break;
            }

            eq->set_params(band->nEQIndex, &band->sFP);

            band->bRecompute = false;
        }

        void saturator::configure_tone_stack(tone_stack_t *stack)
        {
            stage_split_frequencies(stack);
        	configure_stack_band(&stack->sEQ, &stack->sSubBass,     LOSHELF);
        	configure_stack_band(&stack->sEQ, &stack->sBass,        LADDERPASS);
        	configure_stack_band(&stack->sEQ, &stack->sMid,         LADDERPASS);
        	configure_stack_band(&stack->sEQ, &stack->sHigh,        LADDERPASS);
        	configure_stack_band(&stack->sEQ, &stack->sPresence,    LADDERPASS);
        	configure_stack_band(&stack->sEQ, &stack->sAir,         HISHELF);
        }

//        void saturator::setup_eq_filter(dspu::filter_params_t *fp, size_t band, float gain, bool mute, bool enable, bool has_solo, bool solo_band)
//        {
//            // TODO: As we add more settings for the filter bands we will need to to change this,
//
//            fp->nSlope      = 1;
//            fp->fQuality    = 0.0f;
//            fp->fGain       = gain;
//
//            if (band == 0)
//            {
//                fp->nType   = dspu::FLT_DR_APO_LOPASS;
//                fp->fFreq   = sqrtf(vFreqs[0] * vFreqs[1]);
//                fp->fFreq2  = fp->fFreq;
//            }
//            else if (band == (nBands - 1))
//            {
//                fp->nType   = dspu::FLT_DR_APO_HIPASS;
//                fp->fFreq   = sqrtf(vFreqs[band-1] * vFreqs[band]);
//                fp->fFreq2  = fp->fFreq;
//            }
//            else
//            {
//                fp->nType   = dspu::FLT_DR_APO_BANDPASS;
//                fp->fFreq   = sqrtf(vFreqs[band-1] * vFreqs[band]);
//                fp->fFreq2  = sqrtf(vFreqs[band] * vFreqs[band+1]);
//            }
//
//            if (has_solo && (band != solo_band))
//            {
//                fp->nType   = dspu::FLT_NONE;
//                fp->fGain   = meta::saturator::BAND_GAIN_MIN;
//            }
//
//            if (mute >= 0.5f)
//            {
//                fp->nType   = dspu::FLT_NONE;
//                fp->fGain   = meta::saturator::BAND_GAIN_MIN;
//            }
//
//            if (enable < 0.5f)
//            {
//                fp->nType   = dspu::FLT_NONE;
//                fp->fGain   = meta::saturator::BAND_GAIN_MIN;
//            }
//        }

        void saturator::process_stage(stage_t *stage, float *dst, const float *src, size_t count)
        {
            for (size_t n=0; n<count;)
            {
                const size_t to_do = lsp_min(count - n, STAGE_BUFFER_SIZE);

//                check_for_bad_values(src, to_do);

                dsp::mul_k3(vOSStageBuffer, src, stage->fGain, to_do);
//                check_for_bad_values(vOSStageBuffer, to_do);

                stage->sShaper.sShaper.process_overwrite(vOSStageShaperOut, vOSStageBuffer, to_do);
//                check_for_bad_values(vOSStageShaperOut, to_do);
//                check_for_bad_values(vOSStageBuffer, to_do);

                stage->sToneStack.sEQ.process(vOSStageBuffer, vOSStageShaperOut, to_do);
//                check_for_bad_values(vOSStageBuffer, to_do);
//                check_for_bad_values(vOSStageShaperOut, to_do);

                stage->sBypass.process(dst, src, vOSStageBuffer, to_do);
//                check_for_bad_values(vOSStageBuffer, to_do);
//                check_for_bad_values(dst, to_do);
//                check_for_bad_values(src, to_do);

                dst     += to_do;
                src     += to_do;
                n       += to_do;

//                // This is useful to debug where the NaNs are from.
//                for (size_t k=0; k<to_do; ++k)
//                {
//                    if (isnan(vOSStageShaperOut[k]))
//                        return;
//
//                    if (isnan(vOSStageBuffer[k]))
//                        return;
//                }
            }

            if (stage->bMeshSync)
            {
                plug::mesh_t *mesh = stage->pMesh->buffer<plug::mesh_t>();

                if ((mesh != NULL) && (mesh->isEmpty()))
                {
                    // TODO: Memory leak here to fix.
                    stage->sShaper.sShaper.get_map(stage->vDisplayOrdinate, vDisplayAbscissa, meta::saturator::MESH_SIZE);

                    dsp::copy(mesh->pvData[0], vDisplayAbscissa,        meta::saturator::MESH_SIZE);
                    dsp::copy(mesh->pvData[1], stage->vDisplayOrdinate, meta::saturator::MESH_SIZE);
                    mesh->data(2, meta::saturator::MESH_SIZE);
                }

                stage->bMeshSync = false;
            }
        }

        void saturator::process_stages(channel_t *c, float *dst, const float *src, size_t count)
        {
            for (size_t n=0; n<count;)
            {
                const size_t to_do = lsp_min(count - n, STAGE_BUFFER_SIZE);

//                check_for_bad_values(src, to_do);

                dsp::copy(vOSStageAccBuffer, src, to_do);
//                check_for_bad_values(vOSStageAccBuffer, to_do);

                for (size_t s=0; s<nStages; ++s)
                {
//                    check_for_bad_values(vOSStageAccBuffer, to_do);
                    process_stage(&c->vStages[s], vOSStageAccBuffer, vOSStageAccBuffer, to_do);
//                    check_for_bad_values(vOSStageAccBuffer, to_do);
                }

//                check_for_bad_values(vOSStageAccBuffer, to_do);
                dsp::copy(dst, vOSStageAccBuffer, to_do);
//                check_for_bad_values(dst, to_do);

                dst     += to_do;
                src     += to_do;
                n       += to_do;
            }
        }

        void saturator::update_stack_band_settings(stack_band_t *band)
        {
            float gain = band->pGain->value();
            if (gain != band->fPV_pGain)
            {
                band->fPV_pGain     = gain;
                band->bRecompute    = true;
            }

            float center = band->pCenter->value();
            if (center != band->fPV_pCenter)
            {
                band->fPV_pCenter   = center;
                band->bRecompute    = true;
            }

            float enabled = band->pEnabled->value();
            if (enabled != band->fPV_pEnabled)
            {
                band->fPV_pEnabled  = enabled;
                band->bRecompute    = true;
            }
        }

        void saturator::update_tone_stack_settings(tone_stack_t *stack)
        {
            update_stack_band_settings(&stack->sSubBass);
            update_stack_band_settings(&stack->sBass);
            update_stack_band_settings(&stack->sMid);
            update_stack_band_settings(&stack->sHigh);
            update_stack_band_settings(&stack->sPresence);
            update_stack_band_settings(&stack->sAir);
        }

        void saturator::update_oversampler_settings(oversampler_t *ovs)
        {
            size_t overmode = ovs->pMode->value();
            if (overmode != ovs->nPV_pMode)
            {
                ovs->nPV_pMode   = overmode;
                ovs->bRecompute  = true;
            }
        }

        void saturator::update_shaper_settings(shaper_t *shaper)
        {
            float slope = shaper->pSlope->value();
            if (slope != shaper->fPV_pSlope)
            {
                shaper->fPV_pSlope          = slope;
                shaper->nUpdate            |= UPD_SLOPE;
            }

            float shape = shaper->pShape->value();
            if (shape != shaper->fPV_pShape)
            {
                shaper->fPV_pShape          = shape;
                shaper->nUpdate            |= UPD_SHAPE;
            }

            float hlvl = shaper->pHighLevel->value();
            if (hlvl != shaper->fPV_pHighLevel)
            {
                shaper->fPV_pHighLevel      = hlvl;
                shaper->nUpdate            |= UPD_HIGH_LEVEL;
            }

            float llvl = shaper->pLowLevel->value();
            if (llvl != shaper->fPV_pLowLevel)
            {
                shaper->fPV_pLowLevel       = llvl;
                shaper->nUpdate            |= UPD_LOW_LEVEL;
            }

            float radius = shaper->pRadius->value();
            if (radius != shaper->fPV_pRadius)
            {
                shaper->fPV_pRadius         = radius;
                shaper->nUpdate            |= UPD_RADIUS;
            }

            float lvls = shaper->pLevels->value();
            if (lvls != shaper->fPV_pLevels)
            {
                shaper->fPV_pLevels         = lvls;
                shaper->nUpdate            |= UPD_LEVELS;
            }

            float ccomp = shaper->pCCompanding->value();
            if (ccomp != shaper->fPV_pCCompanding)
            {
                shaper->fPV_pCCompanding    = ccomp;
                shaper->nUpdate            |= UPD_C_COMPANDING;
            }

            float qcomp = shaper->pQCompanding->value();
            if (qcomp != shaper->fPV_pQCompanding)
            {
                shaper->fPV_pQCompanding    = qcomp;
                shaper->nUpdate            |= UPD_Q_COMPANDING;
            }

            float bias = shaper->pBias->value();
            if (bias != shaper->fPV_pBias)
            {
                shaper->fPV_pBias           = bias;
                shaper->nUpdate            |= UPD_BIAS;
            }

            float drive = shaper->pDrive->value();
            if (drive != shaper->fPV_pDrive)
            {
                shaper->fPV_pDrive          = drive;
                shaper->nUpdate            |= UPD_DRIVE;
            }

            float blend = shaper->pBlend->value();
            if (blend != shaper->fPV_pBlend)
            {
                shaper->fPV_pBlend          = blend;
                shaper->nUpdate            |= UPD_BLEND;
            }

            size_t fcn = shaper->pShapingFcn->value();
            if (fcn != shaper->nPV_pShapingFcn)
            {
                shaper->nPV_pShapingFcn     = fcn;
                shaper->nUpdate            |= UPD_SHAPING_FCN;
            }
        }

        void saturator::update_stage_settings(stage_t *stage)
        {
            bool bypass = stage->pBypass->value() >= 0.5f;
            stage->sBypass.set_bypass(bypass);

            float gain = stage->pGain->value();
            if (gain != stage->fPV_pGain)
            {
                stage->fPV_pGain = gain;
            }

            update_tone_stack_settings(&stage->sToneStack);
            update_shaper_settings(&stage->sShaper);
        }

        void saturator::update_settings()
        {
            bool bypass = pBypass->value() >= 0.5f;

            for (size_t i=0; i<nChannels; ++i)
            {
                channel_t *c = &vChannels[i];

                c->sBypass.set_bypass(bypass);

                // Pre
                c->fPV_pPreGain = c->pPreGain->value();
                update_tone_stack_settings(&c->sPreStack);

                // Oversampler
                update_oversampler_settings(&c->sOversampler);

                // Stages
                for (size_t s=0; s<nStages; ++s)
                {
                    stage_t* stage = &c->vStages[s];
                    update_stage_settings(stage);
                }

                // Post
                c->fPV_pPostGain = c->pPostGain->value();
                update_tone_stack_settings(&c->sPostStack);
            }

            // Output comment to log
        #ifdef LSP_TRACE
            if (pComment != NULL)
            {
                const char *str = pComment->buffer<char>();
                if (str != NULL)
                {
                    lsp_trace("Current comment is: %s", str);
                }
            }
        #endif /* LSP_TRACE */
        }

        void saturator::process(size_t samples)
        {
            // Process each channel independently
            for (size_t i=0; i<nChannels; ++i)
            {
                channel_t *c = &vChannels[i];

                commit_staged_state_change(c);

                // Get input and output buffers
                const float *in         = c->pIn->buffer<float>();
                float *out              = c->pOut->buffer<float>();
                if ((in == NULL) || (out == NULL))
                    continue;

                // Process the channel with BUFFER_SIZE chunks
                // Note: since input buffer pointer can be the same to output buffer pointer,
                // we need to store the processed signal data to temporary buffer before
                // it gets processed by the dspu::Bypass processor.
                for (size_t n=0; n<samples; )
                {
                    const size_t to_do      = lsp_min(samples - n, BUFFER_SIZE);
                    const size_t to_do_up   = c->sOversampler.nOversampling * to_do;

//                    check_for_bad_values(in, to_do);
                    c->sPreStack.sEQ.process(vBuffer, in, to_do);
//                    check_for_bad_values(vBuffer, to_do);
                    dsp::mul_k2(vBuffer, c->fPreGain, to_do);
//                    check_for_bad_values(vBuffer, to_do);

                    c->sOversampler.sOvs.upsample(vOSBuffer, vBuffer, to_do);
//                    check_for_bad_values(vOSBuffer, to_do);
                    process_stages(c, vOSStageOut, vOSBuffer, to_do_up);
//                    check_for_bad_values(vOSBuffer, to_do_up);
//                    check_for_bad_values(vOSStageOut, to_do_up);
                    c->sOversampler.sOvs.downsample(vStageOut, vOSStageOut, to_do);
//                    check_for_bad_values(vStageOut, to_do);

                    dsp::mul_k2(vStageOut, c->fPostGain, to_do);
//                    check_for_bad_values(vStageOut, to_do);

                    c->sPostStack.sEQ.process(vBuffer, vStageOut, to_do);
//                    check_for_bad_values(vBuffer, to_do);

                    // Process the
                    //  - dry (unprocessed) signal stored in 'in'
                    //  - wet (processed) signal stored in 'vBuffer'
                    // Output the result to 'out' buffer
                    c->sBypass.process(out, in, vBuffer, to_do);
//                    check_for_bad_values(out, to_do);

                    // Increment pointers
                    in                     +=  to_do;
                    out                    +=  to_do;
                    n                      +=  to_do;
                }
            }
        }

        void saturator::dump_filter_params(dspu::IStateDumper *v, dspu::filter_params_t *p) const
        {
            v->begin_object(p, sizeof(dspu::filter_params_t));
            {
                v->write("nType", &p->nType);
                v->write("nSlope", &p->nSlope);
                v->write("fFreq", &p->fFreq);
                v->write("fFreq2", &p->fFreq2);
                v->write("fGain", &p->fGain);
                v->write("fQuality", &p->fQuality);
            }
            v->end_object();
        }

        void saturator::dump_stack_band(dspu::IStateDumper *v, stack_band_t *band) const
        {
            v->begin_object(band, sizeof(stack_band_t));
            {
                v->write("nEQIndex", &band->nEQIndex);

                v->write("fGain", &band->fGain);
                v->write("fCenter", &band->fCenter);
                v->write("fLow", &band->fLow);
                v->write("fHigh", &band->fHigh);
                v->write("bEnabled", &band->bEnabled);

                dump_filter_params(v, &band->sFP);

                v->write("pGain", &band->pGain);
                v->write("pCenter", &band->pCenter);
                v->write("pEnabled", &band->pEnabled);

                v->write("fPV_pGain", &band->fPV_pGain);
                v->write("fPV_pCenter", &band->fPV_pCenter);
                v->write("fPV_pEnabled", &band->fPV_pEnabled);
                v->write("bRecompute", &band->bRecompute);
            }
            v->end_object();
        }

        void saturator::dump_tone_stack(dspu::IStateDumper *v, tone_stack_t *stack) const
        {
            v->begin_object(stack, sizeof(tone_stack_t));
            {
                v->write_object("sEQ", &stack->sEQ);

                dump_filter_params(v, &stack->sDCBlockFP);
                dump_filter_params(v, &stack->sAntialFP);

                dump_stack_band(v, &stack->sSubBass);
                dump_stack_band(v, &stack->sBass);
                dump_stack_band(v, &stack->sMid);
                dump_stack_band(v, &stack->sHigh);
                dump_stack_band(v, &stack->sPresence);
                dump_stack_band(v, &stack->sAir);
            }
            v->end_object();
        }

        void saturator::dump_oversampler(dspu::IStateDumper *v, oversampler_t *ovs) const
        {
            v->begin_object(ovs, sizeof(oversampler_t));
            {
                v->write_object("sOvs", &ovs->sOvs);

                v->write("enOverMode", &ovs->enOverMode);
                v->write("nOversampling", &ovs->nOversampling);
                v->write("nOverSampleRate", &ovs->nOverSampleRate);

                v->write("pMode", &ovs->pMode);

                v->write("nPV_pMode", &ovs->nPV_pMode);
                v->write("bRecompute", &ovs->bRecompute);
            }
            v->end_object();
        }

        void saturator::dump_shaper(dspu::IStateDumper *v, shaper_t *shaper) const
        {
            v->begin_object(shaper, sizeof(shaper_t));
            {
                v->write_object("sShaper", &shaper->sShaper);

                v->write("fSlope", &shaper->fSlope);
                v->write("fShape", &shaper->fShape);
                v->write("fHighLevel", &shaper->fHighLevel);
                v->write("fLowLevel", &shaper->fLowLevel);
                v->write("fRadius", &shaper->fRadius);
                v->write("fLevels", &shaper->fLevels);
                v->write("fCCompanding", &shaper->fCCompanding);
                v->write("fQCompanding", &shaper->fQCompanding);
                v->write("fBias", &shaper->fBias);
                v->write("fDrive", &shaper->fDrive);
                v->write("fBlend", &shaper->fBlend);
                v->write("enShapingFcn", &shaper->enShapingFcn);

                v->write("pSlope", &shaper->pSlope);
                v->write("pShape", &shaper->pShape);
                v->write("pHighLevel", &shaper->pHighLevel);
                v->write("pLowLevel", &shaper->pLowLevel);
                v->write("pRadius", &shaper->pRadius);
                v->write("pLevels", &shaper->pLevels);
                v->write("pCCompanding", &shaper->pCCompanding);
                v->write("pQCompanding", &shaper->pQCompanding);
                v->write("pBias", &shaper->pBias);
                v->write("pDrive", &shaper->pDrive);
                v->write("pBlend", &shaper->pBlend);
                v->write("pShapingFcn", &shaper->pShapingFcn);

                v->write("fPV_pSlope", &shaper->fPV_pSlope);
                v->write("fPV_pShape", &shaper->fPV_pShape);
                v->write("fPV_pHighLevel", &shaper->fPV_pHighLevel);
                v->write("fPV_pLowLevel", &shaper->fPV_pLowLevel);
                v->write("fPV_pRadius", &shaper->fPV_pRadius);
                v->write("fPV_pLevels", &shaper->fPV_pLevels);
                v->write("fPV_pCCompanding", &shaper->fPV_pCCompanding);
                v->write("fPV_pQCompanding", &shaper->fPV_pQCompanding);
                v->write("fPV_pBias", &shaper->fPV_pBias);
                v->write("fPV_pDrive", &shaper->fPV_pDrive);
                v->write("fPV_pBlend", &shaper->fPV_pBlend);
                v->write("nPV_pShapingFcn", &shaper->nPV_pShapingFcn);

                v->write("nUpdate", &shaper->nUpdate);
            }
            v->end_object();
        }

        void saturator::dump_stage(dspu::IStateDumper *v, stage_t *stage) const
        {
            v->begin_object(stage, sizeof(stage_t));
            {
                v->write_object("sBypass", &stage->sBypass);
                v->write("fGain", &stage->fGain);
                dump_tone_stack(v, &stage->sToneStack);
                dump_shaper(v, &stage->sShaper);
                v->write("bMeshSync", &stage->bMeshSync);

                v->write("vDisplayOrdinate", &stage->vDisplayOrdinate);

                v->write("pBypass", &stage->pBypass);
                v->write("pGain", &stage->pGain);
                v->write("pMesh", &stage->pMesh);

                v->write("fPV_pGain", &stage->fPV_pGain);
            }
            v->end_object();
        }

        void saturator::dump_channel(dspu::IStateDumper *v, channel_t *channel) const
        {
            v->begin_object(channel, sizeof(channel_t));
            {
                v->write_object("sBypass", &channel->sBypass);

                dump_tone_stack(v, &channel->sPreStack);
                v->write("fPreGain", &channel->fPreGain);

                dump_oversampler(v, &channel->sOversampler);

                v->begin_array("vChannels", vChannels, nChannels);
                for (size_t n=0; n<nStages; ++n)
                {
                    dump_stage(v, &channel->vStages[n]);
                }
                v->end_array();

                dump_tone_stack(v, &channel->sPostStack);
                v->write("fPostGain", &channel->fPostGain);

                v->write("pIn", &channel->pIn);
                v->write("pOut", &channel->pOut);

                v->write("pPreGain", &channel->pPreGain);
                v->write("pPostGain", &channel->pPostGain);
                v->write("fPV_pPreGain", &channel->fPV_pPreGain);
                v->write("fPV_pPostGain", &channel->fPV_pPostGain);
            }
            v->end_object();
        }

        void saturator::dump(dspu::IStateDumper *v) const
        {
            plug::Module::dump(v);

            v->write("nSampleRate", nSampleRate);
            v->write("nStages", nStages);
            v->write("nChannels", nChannels);

            v->begin_array("vChannels", vChannels, nChannels);
            for (size_t i=0; i<nChannels; ++i)
            {
                dump_channel(v, &vChannels[i]);
            }
            v->end_array();

            v->write("vBuffer", vBuffer);
            v->write("vStageOut", vStageOut);

            v->write("vOSBuffer", vOSBuffer);
            v->write("vOSStageOut", vOSStageOut);

            v->write("vOSStageShaperOut", vOSStageShaperOut);
            v->write("vOSStageBuffer", vOSStageBuffer);
            v->write("vOSStageAccBuffer", vOSStageAccBuffer);

            v->write("vDisplayAbscissa", vDisplayAbscissa);

            v->write("pBypass", pBypass);
            v->write("pStageSel", pStageSel);
            v->write("pComment", pComment);

            v->write("pData", pData);
        }

    } /* namespace plugins */
} /* namespace lsp */


