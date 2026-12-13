#include "WebParser.h"

#include "WebSyntaxWriter.h"
#include "Json.h"

#include <limits>
#include <sstream>
#include <algorithm>

namespace web
{

  namespace
  {
    std::string colourPrimariesToString(uint32_t value)
    {
      switch(value)
      {
        case 1: return "bt709";
        case 2: return "Unspecified";
        case 4: return "bt470m";
        case 5: return "bt470bg";
        case 6: return "smpte170m";
        case 7: return "smpte240m";
        case 8: return "film";
        case 9: return "bt2020";
        default: return "Reserved";
      }
    }

    // 计算 SPS 每个 short_term_ref_pic_set 的 delta POC 列表（递归处理 RPS 预测）
    void computeSpsRpsDeltas(const HEVC::SPS &sps, std::vector<std::vector<int> > &out)
    {
      out.clear();
      out.resize(sps.short_term_ref_pic_set.size());
      for(std::size_t idx = 0; idx < sps.short_term_ref_pic_set.size(); idx++)
      {
        const HEVC::ShortTermRefPicSet &rps = sps.short_term_ref_pic_set[idx];
        if(idx == 0 || !rps.inter_ref_pic_set_prediction_flag)
        {
          for(std::size_t i = 0; i < rps.delta_poc_s0_minus1.size(); i++)
            out[idx].push_back(-(int)(rps.delta_poc_s0_minus1[i] + 1));
          for(std::size_t i = 0; i < rps.delta_poc_s1_minus1.size(); i++)
            out[idx].push_back((int)(rps.delta_poc_s1_minus1[i] + 1));
        }
        else
        {
          std::size_t refIdx = idx - (rps.delta_idx_minus1 + 1);
          if(refIdx >= out.size()) continue;
          int deltaRps = (rps.delta_rps_sign ? 1 : -1) * ((int)rps.abs_delta_rps_minus1 + 1);
          const std::vector<int> &refDeltas = out[refIdx];
          for(std::size_t j = 0; j < refDeltas.size(); j++)
          {
            int d = refDeltas[j] + deltaRps;
            bool use = true;
            if(j < rps.used_by_curr_pic_flag.size())
            {
              use = rps.used_by_curr_pic_flag[j] != 0;
              if(!use && j < rps.use_delta_flag.size()) use = rps.use_delta_flag[j] != 0;
            }
            if(use) out[idx].push_back(d);
          }
          if(rps.used_by_curr_pic_flag.size() > refDeltas.size() && rps.used_by_curr_pic_flag[refDeltas.size()])
            out[idx].push_back(deltaRps);
        }
      }
    }

    std::string transferCharacteristicsToString(uint32_t value)
    {
      switch(value)
      {
        case 1: return "bt709";
        case 2: return "Unspecified";
        case 4: return "bt470m";
        case 5: return "bt470bg";
        case 6: return "smpte170m";
        case 7: return "smpte240m";
        case 8: return "linear";
        case 9: return "log100";
        case 10: return "log316";
        case 11: return "iec61966-2-4";
        case 12: return "bt1361e";
        case 13: return "iec61966-2-1";
        case 14: return "bt2020-10";
        case 15: return "bt2020-12";
        case 16: return "smpte-st-2084";
        case 17: return "smpte-st-428";
        case 18: return "arib-std-b67";
        default: return "Reserved";
      }
    }

    std::string matrixCoefficientsToString(uint32_t value)
    {
      switch(value)
      {
        case 0: return "GBR";
        case 1: return "bt709";
        case 2: return "Unspecified";
        case 4: return "fcc";
        case 5: return "bt470bg";
        case 6: return "smpte170m";
        case 7: return "smpte240m";
        case 8: return "YCgCo";
        case 9: return "bt2020nc";
        case 10: return "bt2020c";
        default: return "Reserved";
      }
    }

    std::string profileName(std::size_t profile)
    {
      switch(profile)
      {
        case 1: return "Main";
        case 2: return "Main 10";
        case 3: return "Main Still Picture";
        default:
        {
          std::stringstream ss;
          ss << profile << " (UNKNOWN)";
          return ss.str();
        }
      }
    }

    std::string tierName(std::size_t tier)
    {
      switch(tier)
      {
        case 0: return "Main";
        case 1: return "High";
        default: return "NOT PRESENT";
      }
    }

    std::string formatDouble(double d)
    {
      std::stringstream ss;
      ss << d;
      return ss.str();
    }
  }

  WebParser::WebParser():
    m_totalSize(0)
    ,m_nalusNumber(0)
    ,m_INumber(0)
    ,m_PNumber(0)
    ,m_BNumber(0)
    ,m_profile(std::numeric_limits<std::size_t>::max())
    ,m_level(std::numeric_limits<std::size_t>::max())
    ,m_tier(std::numeric_limits<std::size_t>::max())
    ,m_frameNum(0)
    ,m_profilePresent(false)
    ,m_prevSliceType(HEVC::Slice::NONE_SLICE)
    ,m_pocMsb(0)
    ,m_prevPicOrderCntLsb(0)
    ,m_pocInitialized(false)
  {
  }

  WebParser::~WebParser()
  {
  }

  void WebParser::reset()
  {
    m_nalus.clear();
    m_warnings.clear();
    m_totalSize = 0;
    m_nalusNumber = 0;
    m_INumber = 0;
    m_PNumber = 0;
    m_BNumber = 0;
    m_profile = std::numeric_limits<std::size_t>::max();
    m_level = std::numeric_limits<std::size_t>::max();
    m_tier = std::numeric_limits<std::size_t>::max();
    m_frameNum = 0;
    m_profilePresent = false;
    m_prevSliceType = HEVC::Slice::NONE_SLICE;
    m_pocMsb = 0;
    m_prevPicOrderCntLsb = 0;
    m_pocInitialized = false;
    m_lastSPS.reset();
    m_masteringDisplayInfo.reset();
    m_cllInfo.reset();
    m_hdrVivid.reset();
    m_altTransfer.reset();
    m_pendingHdrVivid.reset();
    m_hdrVividByFrame.clear();
    m_vpsMap.clear();
    m_spsMap.clear();
    m_ppsMap.clear();
  }

  void WebParser::setTotalSize(std::size_t size)
  {
    m_totalSize = size;
  }

  int WebParser::calcSliceQp(std::shared_ptr<HEVC::Slice> pSlice)
  {
    if(!pSlice)
      return -1;
    int qp = 26 + pSlice -> slice_qp_delta;
    auto it = m_ppsMap.find(pSlice -> slice_pic_parameter_set_id);
    if(it != m_ppsMap.end() && it->second)
      qp += it->second -> init_qp_minus26;
    return qp;
  }

  void WebParser::fillPocAndRefs(NALUEntry &e, std::shared_ptr<HEVC::Slice> pSlice)
  {
    std::shared_ptr<HEVC::SPS> sps;
    auto ppsIt = m_ppsMap.find(pSlice -> slice_pic_parameter_set_id);
    if(ppsIt != m_ppsMap.end() && ppsIt->second)
    {
      auto spsIt = m_spsMap.find(ppsIt->second -> pps_seq_parameter_set_id);
      if(spsIt != m_spsMap.end())
        sps = spsIt->second;
    }
    if(!sps)
      sps = m_lastSPS;

    int pocLsb = (int)pSlice -> slice_pic_order_cnt_lsb;
    int maxLsb = sps ? (1 << (int)(sps -> log2_max_pic_order_cnt_lsb_minus4 + 4)) : 1;

    int msb = m_pocMsb;
    if(m_pocInitialized)
    {
      if(pocLsb < m_prevPicOrderCntLsb && (m_prevPicOrderCntLsb - pocLsb) >= maxLsb / 2)
        msb += maxLsb;
      else if(pocLsb > m_prevPicOrderCntLsb && (pocLsb - m_prevPicOrderCntLsb) > maxLsb / 2)
        msb -= maxLsb;
    }
    int pocFull = msb + pocLsb;
    m_prevPicOrderCntLsb = pocLsb;
    m_pocMsb = msb;
    m_pocInitialized = true;

    e.slicePoc = pocFull;

    // 参考帧 POC：从 RPS 的 delta POC 计算（含 RPS 预测推导）
    e.refPocs.clear();
    std::vector<int> deltas;
    auto spsDeltasIt = m_spsRpsDeltas.end();
    if(sps)
      spsDeltasIt = m_spsRpsDeltas.find(sps->sps_seq_parameter_set_id);

    if(pSlice->short_term_ref_pic_set_sps_flag && spsDeltasIt != m_spsRpsDeltas.end())
    {
      std::size_t idx = pSlice->short_term_ref_pic_set_idx;
      if(idx < spsDeltasIt->second.size())
        deltas = spsDeltasIt->second[idx];
    }
    else if(!pSlice->short_term_ref_pic_set.inter_ref_pic_set_prediction_flag)
    {
      for(std::size_t i = 0; i < pSlice->short_term_ref_pic_set.delta_poc_s0_minus1.size(); i++)
        deltas.push_back(-(int)(pSlice->short_term_ref_pic_set.delta_poc_s0_minus1[i] + 1));
      for(std::size_t i = 0; i < pSlice->short_term_ref_pic_set.delta_poc_s1_minus1.size(); i++)
        deltas.push_back((int)(pSlice->short_term_ref_pic_set.delta_poc_s1_minus1[i] + 1));
    }
    else if(sps && spsDeltasIt != m_spsRpsDeltas.end())
    {
      // slice 级预测 RPS：参考 SPS 的 RPS（stRpsIdx = num_short_term_ref_pic_sets）
      const HEVC::ShortTermRefPicSet &rps = pSlice->short_term_ref_pic_set;
      std::size_t stRpsIdx = sps->num_short_term_ref_pic_sets;
      std::size_t refIdx = stRpsIdx - (rps.delta_idx_minus1 + 1);
      int deltaRps = (rps.delta_rps_sign ? 1 : -1) * ((int)rps.abs_delta_rps_minus1 + 1);
      if(refIdx < spsDeltasIt->second.size())
      {
        const std::vector<int> &refDeltas = spsDeltasIt->second[refIdx];
        for(std::size_t j = 0; j < refDeltas.size(); j++)
        {
          int d = refDeltas[j] + deltaRps;
          bool use = true;
          if(j < rps.used_by_curr_pic_flag.size())
          {
            use = rps.used_by_curr_pic_flag[j] != 0;
            if(!use && j < rps.use_delta_flag.size()) use = rps.use_delta_flag[j] != 0;
          }
          if(use) deltas.push_back(d);
        }
        if(rps.used_by_curr_pic_flag.size() > refDeltas.size() && rps.used_by_curr_pic_flag[refDeltas.size()])
          deltas.push_back(deltaRps);
      }
    }

    for(std::size_t k = 0; k < deltas.size(); k++)
      e.refPocs.push_back(pocFull + deltas[k]);
  }

  void WebParser::onNALUnit(std::shared_ptr<HEVC::NALUnit> pNALUnit, const HEVC::Parser::Info *pInfo)
  {
    NALUEntry e;
    e.offset = pInfo -> m_position;
    e.length = 0;
    e.type = (uint32_t)pNALUnit -> m_nalHeader.type;
    e.typeName = ConvToString::NALUnitType(pNALUnit -> m_nalHeader.type);
    e.sliceType = -1;
    e.sliceQp = -1;
    e.slicePoc = -1;
    e.frameNum = -1;
    e.sliceAddr = 0;
    e.firstSlice = 0;
    e.nal = pNALUnit;

    m_nalusNumber++;

    using namespace HEVC;

    switch(pNALUnit -> m_nalHeader.type)
    {
      case NAL_VPS:
      {
        std::shared_ptr<VPS> pVPS = std::dynamic_pointer_cast<VPS>(pNALUnit);
        e.info = "Video Parameter Set";
        e.color = "#FF8888";
        m_profile = pVPS -> profile_tier_level.general_profile_idc;
        m_tier = pVPS -> profile_tier_level.general_tier_flag;
        m_level = pVPS -> profile_tier_level.general_level_idc;
        m_profilePresent = true;
        m_vpsMap[pVPS -> vps_video_parameter_set_id] = pVPS;
        break;
      }

      case NAL_SPS:
      {
        std::shared_ptr<SPS> pSPS = std::dynamic_pointer_cast<SPS>(pNALUnit);
        e.info = "Sequence Parameter Set";
        e.color = "#FF8888";
        m_profile = pSPS -> profile_tier_level.general_profile_idc;
        m_tier = pSPS -> profile_tier_level.general_tier_flag;
        m_level = pSPS -> profile_tier_level.general_level_idc;
        m_profilePresent = true;
        m_lastSPS = pSPS;
        m_spsMap[pSPS -> sps_seq_parameter_set_id] = pSPS;
        computeSpsRpsDeltas(*pSPS, m_spsRpsDeltas[pSPS -> sps_seq_parameter_set_id]);
        break;
      }

      case NAL_PPS:
      {
        std::shared_ptr<PPS> pPPS = std::dynamic_pointer_cast<PPS>(pNALUnit);
        e.info = "Picture Parameter Set";
        e.color = "#FF8888";
        m_ppsMap[pPPS -> pps_pic_parameter_set_id] = pPPS;
        break;
      }

      case NAL_IDR_W_RADL:
      case NAL_IDR_N_LP:
      {
        std::shared_ptr<Slice> pSlice = std::dynamic_pointer_cast<Slice>(pNALUnit);
        e.info = "IDR Slice #" + std::to_string(m_frameNum);
        e.color = "red";
        e.sliceType = 2; // I
        fillPocAndRefs(e, pSlice);
        e.sliceQp = calcSliceQp(pSlice);
        e.sliceAddr = pSlice -> slice_segment_address;
        e.firstSlice = pSlice -> first_slice_segment_in_pic_flag;
        e.frameNum = (int)m_frameNum;
        if(m_pendingHdrVivid)
        {
          m_hdrVividByFrame[(int)m_frameNum] = m_pendingHdrVivid;
          m_pendingHdrVivid.reset();
        }
        m_frameNum++;
        m_INumber++;
        m_prevSliceType = HEVC::Slice::I_SLICE;
        break;
      }

      case NAL_TRAIL_R:
      case NAL_TSA_R:
      case NAL_STSA_R:
      case NAL_RADL_R:
      case NAL_RASL_R:
      case NAL_TRAIL_N:
      case NAL_TSA_N:
      case NAL_STSA_N:
      case NAL_RADL_N:
      case NAL_RASL_N:
      case NAL_BLA_W_LP:
      case NAL_BLA_W_RADL:
      case NAL_BLA_N_LP:
      case NAL_CRA_NUT:
      {
        std::shared_ptr<Slice> pSlice = std::dynamic_pointer_cast<Slice>(pNALUnit);
        fillPocAndRefs(e, pSlice);
        e.sliceQp = calcSliceQp(pSlice);
        e.sliceAddr = pSlice -> slice_segment_address;
        e.firstSlice = pSlice -> first_slice_segment_in_pic_flag;

        if(pSlice -> dependent_slice_segment_flag)
        {
          e.info = "Dependent Slice";
          // m_prevSliceType 是 HEVC 枚举(B=0,P=1,I=2)，需映射到 JSON 约定(0=P,1=B,2=I)
          switch(m_prevSliceType)
          {
            case HEVC::Slice::B_SLICE: e.sliceType = 1; m_BNumber++; break;
            case HEVC::Slice::P_SLICE: e.sliceType = 0; m_PNumber++; break;
            case HEVC::Slice::I_SLICE: e.sliceType = 2; m_INumber++; break;
            case HEVC::Slice::NONE_SLICE: break;
          }
        }
        else
        {
          switch(pSlice -> slice_type)
          {
            case HEVC::Slice::B_SLICE:
            {
              e.info = "B Slice #" + std::to_string(m_frameNum);
              e.color = "#00B050";
              e.sliceType = 1; // B
              m_BNumber++;
              break;
            }
            case HEVC::Slice::P_SLICE:
              e.info = "P Slice #" + std::to_string(m_frameNum);
              e.color = "#4d94e8";
              e.sliceType = 0; // P
              m_PNumber++;
              break;
            case HEVC::Slice::I_SLICE:
              e.info = "I Slice #" + std::to_string(m_frameNum);
              e.color = "#CD9B1D";
              e.sliceType = 2; // I
              m_INumber++;
              break;
            default:
              break;
          }
          m_prevSliceType = (HEVC::Slice::SliceType)pSlice -> slice_type;
        }
        e.frameNum = (int)m_frameNum;
        if(m_pendingHdrVivid)
        {
          m_hdrVividByFrame[(int)m_frameNum] = m_pendingHdrVivid;
          m_pendingHdrVivid.reset();
        }
        m_frameNum++;
        break;
      }

      case NAL_AUD:
        e.info = "Access unit delimiter";
        break;

      case NAL_EOS_NUT:
        e.info = "End of sequence";
        break;

      case NAL_EOB_NUT:
        e.info = "End of bitstream";
        break;

      case NAL_FD_NUT:
        e.info = "Filler data";
        break;

      case NAL_SEI_PREFIX:
      case NAL_SEI_SUFFIX:
      {
        e.info = "Supplemental Enhancement Information";
        e.color = "#BCEE68";

        std::shared_ptr<SEI> pSEI = std::dynamic_pointer_cast<SEI>(pNALUnit);
        for(std::size_t i = 0; i < pSEI -> sei_message.size(); i++)
        {
          std::size_t payloadType = 0;
          for(std::size_t k = 0; k < pSEI -> sei_message[i].num_payload_type_ff_bytes; k++)
            payloadType += 255;
          payloadType += pSEI -> sei_message[i].last_payload_type_byte;

          if(payloadType == HEVC::SeiMessage::MASTERING_DISPLAY_INFO)
            m_masteringDisplayInfo = std::dynamic_pointer_cast<HEVC::MasteringDisplayInfo>(pSEI -> sei_message[i].sei_payload);
          else if(payloadType == HEVC::SeiMessage::CONTENT_LIGHT_LEVEL_INFO)
            m_cllInfo = std::dynamic_pointer_cast<HEVC::ContentLightLevelInfo>(pSEI -> sei_message[i].sei_payload);
          else if(payloadType == HEVC::SeiMessage::ALTERNATIVE_TRANSFER_CHARACTERISTICS)
            m_altTransfer = std::dynamic_pointer_cast<HEVC::AlternativeTransferCharacteristics>(pSEI -> sei_message[i].sei_payload);
          else if(payloadType == HEVC::SeiMessage::USER_DATA_REGISTERED_ITU_T_T35)
          {
            std::shared_ptr<HEVC::UserDataRegisteredItuTT35> t35 =
              std::dynamic_pointer_cast<HEVC::UserDataRegisteredItuTT35>(pSEI -> sei_message[i].sei_payload);
            if(t35 && t35 -> is_cuva_hdr_vivid)
            {
              m_hdrVivid = t35 -> hdr_vivid;
              m_pendingHdrVivid = t35 -> hdr_vivid;
            }
          }
        }
        break;
      }

      default:
        break;
    }

    m_nalus.push_back(e);
  }

  void WebParser::onWarning(const std::string &warning, const HEVC::Parser::Info *pInfo, HEVC::Parser::WarningType type)
  {
    WarningEntry w;
    w.position = pInfo ? pInfo -> m_position : 0;
    w.message = warning;
    w.type = (int)type;
    m_warnings.push_back(w);
  }

  std::string WebParser::serializeSummary() const
  {
    std::string out;
    out.reserve(4096);

    // length 计算
    std::vector<std::size_t> lengths(m_nalus.size(), 0);
    for(std::size_t i = 0; i < m_nalus.size(); i++)
    {
      std::size_t next = (i + 1 < m_nalus.size()) ? m_nalus[i + 1].offset : m_totalSize;
      if(next >= m_nalus[i].offset)
        lengths[i] = next - m_nalus[i].offset;
    }

    out += "{\"nalus\":[";
    for(std::size_t i = 0; i < m_nalus.size(); i++)
    {
      if(i)
        out += ",";
      out += "{\"offset\":";
      out += std::to_string(m_nalus[i].offset);
      out += ",\"length\":";
      out += std::to_string(lengths[i]);
      out += ",\"type\":";
      out += std::to_string(m_nalus[i].type);
      out += ",\"typeName\":\"";
      out += jsonEscape(m_nalus[i].typeName);
      out += "\",\"info\":\"";
      out += jsonEscape(m_nalus[i].info);
      out += "\",\"color\":\"";
      out += jsonEscape(m_nalus[i].color);
      out += "\",\"sliceType\":";
      out += std::to_string(m_nalus[i].sliceType);
      out += ",\"sliceQp\":";
      out += std::to_string(m_nalus[i].sliceQp);
      out += ",\"slicePoc\":";
      out += std::to_string(m_nalus[i].slicePoc);
      out += ",\"firstSlice\":";
      out += std::to_string(m_nalus[i].firstSlice);
      out += ",\"frameNum\":";
      out += std::to_string(m_nalus[i].frameNum);
      out += ",\"refPocs\":[";
      for(std::size_t r = 0; r < m_nalus[i].refPocs.size(); r++)
      {
        if(r) out += ",";
        out += std::to_string(m_nalus[i].refPocs[r]);
      }
      out += "]";
      out += "}";
    }
    out += "]";

    // streamInfo
    std::size_t slicesNumber = m_INumber + m_PNumber + m_BNumber;
    out += ",\"streamInfo\":{";
    out += "\"nalus\":" + std::to_string(m_nalusNumber);
    out += ",\"slices\":" + std::to_string(slicesNumber);
    out += ",\"i\":" + std::to_string(m_INumber);
    out += ",\"p\":" + std::to_string(m_PNumber);
    out += ",\"b\":" + std::to_string(m_BNumber);
    if(slicesNumber)
    {
      out += ",\"iPct\":" + formatDouble((double)m_INumber * 100.0 / slicesNumber);
      out += ",\"pPct\":" + formatDouble((double)m_PNumber * 100.0 / slicesNumber);
      out += ",\"bPct\":" + formatDouble((double)m_BNumber * 100.0 / slicesNumber);
    }
    if(m_profilePresent)
    {
      out += ",\"profile\":\"" + jsonEscape(profileName(m_profile)) + "\"";
      out += ",\"profileIdc\":" + std::to_string(m_profile);
    }
    else
      out += ",\"profile\":\"NOT PRESENT\"";

    if(m_level != std::numeric_limits<std::size_t>::max())
      out += ",\"level\":\"" + formatDouble((double)m_level / 30.0) + "\"";
    else
      out += ",\"level\":\"NOT PRESENT\"";

    out += ",\"tier\":\"" + jsonEscape(tierName(m_tier)) + "\"";

    int hevcBitDepth = 8;
    int hevcChromaFormat = 1;
    if(m_lastSPS)
    {
      hevcBitDepth = 8 + (int)m_lastSPS -> bit_depth_luma_minus8;
      hevcChromaFormat = (int)m_lastSPS -> chroma_format_idc;
    }
    out += ",\"bitDepth\":" + std::to_string(hevcBitDepth);
    out += ",\"chromaFormat\":" + std::to_string(hevcChromaFormat);
    double fps = -1;
    if(m_lastSPS &&
       m_lastSPS -> vui_parameters_present_flag &&
       m_lastSPS -> vui_parameters.vui_timing_info_present_flag &&
       m_lastSPS -> vui_parameters.vui_num_units_in_tick > 0 &&
       m_lastSPS -> vui_parameters.vui_time_scale > 0)
    {
      fps = (double)m_lastSPS -> vui_parameters.vui_time_scale /
            (double)m_lastSPS -> vui_parameters.vui_num_units_in_tick;
    }
    out += ",\"fps\":" + formatDouble(fps);
    out += "}";

    // HDR info
    out += ",\"hdr\":{";
    int colour_primaries = 2;
    int transfer_characteristics = 2;
    int matrix_coeffs = 2;
    int chroma_loc_top = 0;
    int chroma_loc_bottom = 0;
    int video_full_range_flag = 0;

    if(m_lastSPS && m_lastSPS -> vui_parameters_present_flag &&
       m_lastSPS -> vui_parameters.video_signal_type_present_flag &&
       m_lastSPS -> vui_parameters.colour_description_present_flag)
    {
      colour_primaries = m_lastSPS -> vui_parameters.colour_primaries;
      transfer_characteristics = m_lastSPS -> vui_parameters.transfer_characteristics;
      matrix_coeffs = m_lastSPS -> vui_parameters.matrix_coeffs;
    }

    if(m_lastSPS && m_lastSPS -> vui_parameters_present_flag &&
       m_lastSPS -> vui_parameters.chroma_loc_info_present_flag)
    {
      chroma_loc_top = m_lastSPS -> vui_parameters.chroma_sample_loc_type_top_field;
      chroma_loc_bottom = m_lastSPS -> vui_parameters.chroma_sample_loc_type_bottom_field;
    }

    if(m_lastSPS && m_lastSPS -> vui_parameters_present_flag &&
       m_lastSPS -> vui_parameters.video_signal_type_present_flag)
    {
      video_full_range_flag = m_lastSPS -> vui_parameters.video_full_range_flag;
    }

    out += "\"colourPrimaries\":\"" + jsonEscape(colourPrimariesToString(colour_primaries)) + "\"";
    out += ",\"transferCharacteristics\":\"" + jsonEscape(transferCharacteristicsToString(transfer_characteristics)) + "\"";
    out += ",\"matrixCoefficients\":\"" + jsonEscape(matrixCoefficientsToString(matrix_coeffs)) + "\"";
    if(m_altTransfer)
    {
      uint32_t altVal = m_altTransfer -> alternative_transfer_characteristics;
      out += ",\"hasAltTransfer\":true";
      out += ",\"altTransfer\":" + std::to_string(altVal);
      out += ",\"altTransferName\":\"" + jsonEscape(transferCharacteristicsToString(altVal)) + "\"";
    }
    else
      out += ",\"hasAltTransfer\":false";
    out += ",\"chromaLocTop\":" + std::to_string(chroma_loc_top);
    out += ",\"chromaLocBottom\":" + std::to_string(chroma_loc_bottom);
    out += ",\"fullRange\":" + std::to_string(video_full_range_flag);

    if(m_cllInfo)
    {
      out += ",\"hasCll\":true";
      out += ",\"maxCll\":" + std::to_string(m_cllInfo -> max_content_light_level);
      out += ",\"avgCll\":" + std::to_string(m_cllInfo -> max_pic_average_light_level);
    }
    else
      out += ",\"hasCll\":false";

    if(m_masteringDisplayInfo)
    {
      out += ",\"hasMdi\":true";
      std::stringstream ss;
      ss << "G(" << m_masteringDisplayInfo->display_primary_x[0] << "," << m_masteringDisplayInfo->display_primary_y[0] << "), "
         << "B(" << m_masteringDisplayInfo->display_primary_x[1] << "," << m_masteringDisplayInfo->display_primary_y[1] << "), "
         << "R(" << m_masteringDisplayInfo->display_primary_x[2] << "," << m_masteringDisplayInfo->display_primary_y[2] << "), "
         << "WP(" << m_masteringDisplayInfo->white_point_x << "," << m_masteringDisplayInfo->white_point_y << "), "
         << "L(" << m_masteringDisplayInfo->max_display_mastering_luminance << "," << m_masteringDisplayInfo->min_display_mastering_luminance << ")";
      out += ",\"masteringDisplay\":\"" + jsonEscape(ss.str()) + "\"";
    }
    else
      out += ",\"hasMdi\":false";

    if(m_hdrVivid)
    {
      out += ",\"hasHdrVivid\":true";
      out += ",\"hdrVivid\":{";
      out += "\"systemStartCode\":" + std::to_string(m_hdrVivid->system_start_code);
      out += ",\"numWindows\":" + std::to_string(m_hdrVivid->num_windows);
      out += ",\"windows\":[";
      for(std::size_t w = 0; w < m_hdrVivid->params.size(); w++)
      {
        if(w)
          out += ",";
        const HEVC::HDRVividColorTransformParams &p = m_hdrVivid->params[w];
        out += "{";
        out += "\"minimumMaxrgb\":" + std::to_string(p.minimum_maxrgb);
        out += ",\"averageMaxrgb\":" + std::to_string(p.average_maxrgb);
        out += ",\"varianceMaxrgb\":" + std::to_string(p.variance_maxrgb);
        out += ",\"maximumMaxrgb\":" + std::to_string(p.maximum_maxrgb);
        out += ",\"toneMappingModeFlag\":" + std::to_string(p.tone_mapping_mode_flag);
        out += ",\"toneMapping\":[";
        for(std::size_t i = 0; i < p.tm_params.size(); i++)
        {
          if(i)
            out += ",";
          const HEVC::HDRVividColorToneMappingParams &tm = p.tm_params[i];
          out += "{";
          out += "\"targetedLuminance\":" + std::to_string(tm.targeted_system_display_maximum_luminance);
          out += ",\"baseEnableFlag\":" + std::to_string(tm.base_enable_flag);
          if(tm.base_enable_flag)
          {
            out += ",\"baseParamMP\":" + std::to_string(tm.base_param_m_p);
            out += ",\"baseParamMM\":" + std::to_string(tm.base_param_m_m);
            out += ",\"baseParamMA\":" + std::to_string(tm.base_param_m_a);
            out += ",\"baseParamMB\":" + std::to_string(tm.base_param_m_b);
            out += ",\"baseParamMN\":" + std::to_string(tm.base_param_m_n);
            out += ",\"baseParamK1\":" + std::to_string(tm.base_param_k1);
            out += ",\"baseParamK2\":" + std::to_string(tm.base_param_k2);
            out += ",\"baseParamK3\":" + std::to_string(tm.base_param_k3);
            out += ",\"baseParamDeltaEnableMode\":" + std::to_string(tm.base_param_Delta_enable_mode);
            out += ",\"baseParamDelta\":" + std::to_string(tm.base_param_Delta);
          }
          out += ",\"threeSplineEnableFlag\":" + std::to_string(tm.three_Spline_enable_flag);
          out += ",\"threeSpline\":[";
          for(std::size_t j = 0; j < tm.three_spline.size(); j++)
          {
            if(j)
              out += ",";
            const HEVC::HDRVivid3SplineParams &sp = tm.three_spline[j];
            out += "{";
            out += "\"thMode\":" + std::to_string(sp.th_mode);
            out += ",\"thEnableMb\":" + std::to_string(sp.th_enable_mb);
            out += ",\"thEnable\":" + std::to_string(sp.th_enable);
            out += ",\"thDelta1\":" + std::to_string(sp.th_delta1);
            out += ",\"thDelta2\":" + std::to_string(sp.th_delta2);
            out += ",\"enableStrength\":" + std::to_string(sp.enable_strength);
            out += "}";
          }
          out += "]";
          out += "}";
        }
        out += "]";
        out += ",\"colorSaturationMappingFlag\":" + std::to_string(p.color_saturation_mapping_flag);
        out += ",\"colorSaturationGain\":[";
        for(std::size_t i = 0; i < p.color_saturation_gain.size(); i++)
        {
          if(i)
            out += ",";
          out += std::to_string(p.color_saturation_gain[i]);
        }
        out += "]";
        out += "}";
      }
      out += "]";
      out += "}";
    }
    else
      out += ",\"hasHdrVivid\":false";

    // 逐帧 HDR Vivid 元数据（用于播放时动态 tone mapping，只输出关键字段）
    out += ",\"hdrVividFrames\":[";
    bool firstFrame = true;
    for(std::map<int, std::shared_ptr<HEVC::HDRVivid> >::const_iterator it = m_hdrVividByFrame.begin();
        it != m_hdrVividByFrame.end(); ++it)
    {
      if(!it->second || it->second->params.empty() || it->second->params[0].tm_params.empty())
        continue;
      const HEVC::HDRVividColorTransformParams &p = it->second->params[0];
      const HEVC::HDRVividColorToneMappingParams &tm = p.tm_params[0];
      if(!firstFrame)
        out += ",";
      firstFrame = false;
      out += "{\"f\":" + std::to_string(it->first);
      out += ",\"max\":" + std::to_string(p.maximum_maxrgb);
      out += ",\"lum\":" + std::to_string(tm.targeted_system_display_maximum_luminance);
      if(tm.base_enable_flag)
      {
        out += ",\"mp\":" + std::to_string(tm.base_param_m_p);
        out += ",\"mm\":" + std::to_string(tm.base_param_m_m);
        out += ",\"ma\":" + std::to_string(tm.base_param_m_a);
        out += ",\"mb\":" + std::to_string(tm.base_param_m_b);
        out += ",\"mn\":" + std::to_string(tm.base_param_m_n);
      }
      out += "}";
    }
    out += "]";

    int picW = 0, picH = 0;
    if(m_lastSPS)
    {
      picW = (int)m_lastSPS -> pic_width_in_luma_samples;
      picH = (int)m_lastSPS -> pic_height_in_luma_samples;
    }
    out += ",\"picWidth\":" + std::to_string(picW);
    out += ",\"picHeight\":" + std::to_string(picH);

    out += "}";

    // warnings
    out += ",\"warnings\":[";
    for(std::size_t i = 0; i < m_warnings.size(); i++)
    {
      if(i)
        out += ",";
      out += "{\"position\":";
      out += std::to_string(m_warnings[i].position);
      out += ",\"message\":\"";
      out += jsonEscape(m_warnings[i].message);
      out += "\",\"type\":";
      out += std::to_string(m_warnings[i].type);
      out += "}";
    }
    out += "]";

    out += "}";
    return out;
  }

  std::string WebParser::serializeNalSyntax(std::size_t index) const
  {
    if(index >= m_nalus.size())
      return "{\"n\":\"Invalid index\"}";

    SyntaxWriter writer;
    writer.setParameterSets(m_vpsMap, m_spsMap, m_ppsMap);
    return writer.write(m_nalus[index].nal);
  }

}
