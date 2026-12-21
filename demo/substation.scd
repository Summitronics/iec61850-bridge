<?xml version="1.0" encoding="UTF-8"?>
<!--
  Sample substation for iec61850-demo-ied: one 11 kV feeder bay with a circuit breaker, a
  disconnector and their interlocking, measurements, and an overcurrent protection whose high-set
  stage has two setting groups. demo/gen-config.sh turns it into
  substation.cfg, which the executable embeds. Copyright (C) 2026 Summitronics, GPL-3.0-or-later.
-->
<SCL xmlns="http://www.iec.ch/61850/2003/SCL" version="2007" revision="B" release="4">
  <Header id="SummitronicsDemoSubstation" version="1" revision="0" toolID="hand-written" nameStructure="IEDName"/>
  <Substation name="Demo" desc="Summitronics demo substation">
    <VoltageLevel name="E1" desc="11 kV">
      <Voltage unit="V" multiplier="k">11</Voltage>
      <Bay name="Q01" desc="Feeder 1">
        <ConductingEquipment name="QA1" type="CBR" desc="Circuit breaker">
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="XCBR" lnInst="1"/>
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="CSWI" lnInst="1"/>
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="CILO" lnInst="1"/>
        </ConductingEquipment>
        <ConductingEquipment name="QB1" type="DIS" desc="Busbar disconnector">
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="XSWI" lnInst="1"/>
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="CSWI" lnInst="2"/>
          <LNode iedName="Demo" ldInst="Ctrl" lnClass="CILO" lnInst="2"/>
        </ConductingEquipment>
        <LNode iedName="Demo" ldInst="Meas" lnClass="MMXU" lnInst="1"/>
        <LNode iedName="Demo" ldInst="Prot" lnClass="PTOC" lnInst="1"/>
        <LNode iedName="Demo" ldInst="Prot" lnClass="PTOC" lnInst="2"/>
        <LNode iedName="Demo" ldInst="Prot" lnClass="PTRC" lnInst="1"/>
      </Bay>
    </VoltageLevel>
  </Substation>
  <Communication>
    <SubNetwork name="StationBus" type="8-MMS">
      <ConnectedAP iedName="Demo" apName="AP1">
        <Address>
          <P type="IP">127.0.0.1</P>
          <P type="IP-SUBNET">255.0.0.0</P>
          <P type="OSI-AP-Title">1,3,9999,33</P>
          <P type="OSI-AE-Qualifier">33</P>
          <P type="OSI-PSEL">00000001</P>
          <P type="OSI-SSEL">0001</P>
          <P type="OSI-TSEL">0001</P>
        </Address>
      </ConnectedAP>
    </SubNetwork>
  </Communication>
  <IED name="Demo" manufacturer="Summitronics" type="Demo IED" desc="Feeder bay controller and protection">
    <Services>
      <DynAssociation/>
      <SettingGroups><SGEdit/><ConfSG/></SettingGroups>
      <GetDirectory/>
      <GetDataObjectDefinition/>
      <GetDataSetValue/>
      <DataSetDirectory/>
      <ReadWrite/>
      <GetCBValues/>
      <FileHandling/>
      <ConfLNs fixPrefix="true" fixLnInst="true"/>
      <ReportSettings cbName="Conf" datSet="Conf" rptID="Dyn" optFields="Dyn" bufTime="Dyn" trgOps="Dyn" intgPd="Dyn" owner="true"/>
    </Services>
    <AccessPoint name="AP1">
      <Server>
        <Authentication/>
        <LDevice inst="Prot" desc="Protection">
          <LN0 lnClass="LLN0" lnType="LLN0_Demo" inst="">
            <DataSet name="Trips" desc="Protection start and trip">
              <FCDA ldInst="Prot" lnClass="PTOC" lnInst="1" doName="Str" fc="ST"/>
              <FCDA ldInst="Prot" lnClass="PTOC" lnInst="1" doName="Op" fc="ST"/>
              <FCDA ldInst="Prot" lnClass="PTOC" lnInst="2" doName="Str" fc="ST"/>
              <FCDA ldInst="Prot" lnClass="PTOC" lnInst="2" doName="Op" fc="ST"/>
              <FCDA ldInst="Prot" lnClass="PTRC" lnInst="1" doName="Tr" fc="ST"/>
            </DataSet>
            <ReportControl name="TripsRCB" desc="Protection events" datSet="Trips" rptID="Trips" confRev="1" buffered="false" bufTime="50" intgPd="0">
              <TrgOps dchg="true" qchg="true" gi="true"/>
              <OptFields seqNum="true" timeStamp="true" dataSet="true" reasonCode="true" configRef="true"/>
              <RptEnabled max="2"/>
            </ReportControl>
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="NamPlt">
              <DAI name="vendor"><Val>Summitronics</Val></DAI>
              <DAI name="d"><Val>Feeder 1 overcurrent protection</Val></DAI>
              <DAI name="configRev"><Val>1</Val></DAI>
              <DAI name="ldNs"><Val>IEC 61850-7-4:2007B</Val></DAI>
            </DOI>
            <SettingControl desc="Group 1 normal, group 2 maintenance" numOfSGs="2" actSG="1"/>
          </LN0>
          <LN lnClass="LPHD" lnType="LPHD_Demo" inst="1" prefix="">
            <DOI name="PhyNam"><DAI name="vendor"><Val>Summitronics</Val></DAI><DAI name="model"><Val>Demo IED</Val></DAI></DOI>
            <DOI name="PhyHealth"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
          <LN lnClass="PTOC" lnType="PTOC_Demo" inst="1" prefix="" desc="Phase overcurrent">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="StrVal">
              <SDI name="setMag"><DAI name="f"><Val>800</Val></DAI></SDI>
              <DAI name="d"><Val>Start value in A</Val></DAI>
            </DOI>
            <DOI name="OpDlTmms">
              <DAI name="setVal"><Val>300</Val></DAI>
              <DAI name="d"><Val>Operate delay in ms</Val></DAI>
            </DOI>
          </LN>
          <LN lnClass="PTOC" lnType="PTOC_Demo_Grouped" inst="2" prefix="" desc="Phase overcurrent, high-set stage">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="StrVal">
              <SDI name="setMag"><DAI name="f"><Val>1500</Val></DAI></SDI>
              <DAI name="d"><Val>Start value in A</Val></DAI>
            </DOI>
            <DOI name="OpDlTmms">
              <DAI name="setVal"><Val>100</Val></DAI>
              <DAI name="d"><Val>Operate delay in ms</Val></DAI>
            </DOI>
          </LN>
          <LN lnClass="PTRC" lnType="PTRC_Demo" inst="1" prefix="" desc="Trip conditioning">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
        </LDevice>
        <LDevice inst="Ctrl" desc="Bay control">
          <LN0 lnClass="LLN0" lnType="LLN0_Demo" inst="">
            <DataSet name="Positions" desc="Switch positions and indications">
              <FCDA ldInst="Ctrl" lnClass="XCBR" lnInst="1" doName="Pos" fc="ST"/>
              <FCDA ldInst="Ctrl" lnClass="XSWI" lnInst="1" doName="Pos" fc="ST"/>
              <FCDA ldInst="Ctrl" lnClass="GGIO" lnInst="1" doName="Ind1" fc="ST"/>
            </DataSet>
            <ReportControl name="PositionsRCB" desc="Position changes" datSet="Positions" rptID="Positions" confRev="1" buffered="false" bufTime="50" intgPd="0">
              <TrgOps dchg="true" qchg="true" gi="true"/>
              <OptFields seqNum="true" timeStamp="true" dataSet="true" reasonCode="true" configRef="true"/>
              <RptEnabled max="2"/>
            </ReportControl>
            <ReportControl name="PositionsBRCB" desc="Position changes, buffered" datSet="Positions" rptID="PositionsBuffered" confRev="1" buffered="true" bufTime="50" intgPd="0">
              <TrgOps dchg="true" qchg="true" gi="true"/>
              <OptFields seqNum="true" timeStamp="true" dataSet="true" reasonCode="true" entryID="true" configRef="true"/>
              <RptEnabled max="1"/>
            </ReportControl>
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="NamPlt">
              <DAI name="vendor"><Val>Summitronics</Val></DAI>
              <DAI name="d"><Val>Feeder 1 bay control</Val></DAI>
              <DAI name="configRev"><Val>1</Val></DAI>
              <DAI name="ldNs"><Val>IEC 61850-7-4:2007B</Val></DAI>
            </DOI>
          </LN0>
          <LN lnClass="LPHD" lnType="LPHD_Demo" inst="1" prefix="">
            <DOI name="PhyNam"><DAI name="vendor"><Val>Summitronics</Val></DAI><DAI name="model"><Val>Demo IED</Val></DAI></DOI>
            <DOI name="PhyHealth"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
          <LN lnClass="CSWI" lnType="CSWI_Demo_Sbo" inst="1" prefix="" desc="Circuit breaker control (select before operate)">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="Pos">
              <DAI name="ctlModel"><Val>sbo-with-normal-security</Val></DAI>
              <DAI name="sboTimeout"><Val>30000</Val></DAI>
            </DOI>
          </LN>
          <LN lnClass="CSWI" lnType="CSWI_Demo_Direct" inst="2" prefix="" desc="Disconnector control (direct, enhanced security)">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="Pos">
              <DAI name="ctlModel"><Val>direct-with-enhanced-security</Val></DAI>
            </DOI>
          </LN>
          <LN lnClass="CILO" lnType="CILO_Demo" inst="1" prefix="" desc="Circuit breaker interlocking">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
          <LN lnClass="CILO" lnType="CILO_Demo" inst="2" prefix="" desc="Disconnector interlocking">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
          <LN lnClass="XCBR" lnType="XCBR_Demo" inst="1" prefix="" desc="Circuit breaker">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="Pos"><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
          </LN>
          <LN lnClass="XSWI" lnType="XSWI_Demo" inst="1" prefix="" desc="Busbar disconnector">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="Pos"><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
          </LN>
          <LN lnClass="GGIO" lnType="GGIO_Demo" inst="1" prefix="" desc="Bay lamp test">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="SPCSO1"><DAI name="ctlModel"><Val>direct-with-normal-security</Val></DAI></DOI>
          </LN>
        </LDevice>
        <LDevice inst="Meas" desc="Measurements">
          <LN0 lnClass="LLN0" lnType="LLN0_Demo" inst="">
            <DataSet name="Measurements" desc="Feeder measurements">
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="TotW" fc="MX"/>
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="TotVAr" fc="MX"/>
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="TotPF" fc="MX"/>
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="Hz" fc="MX"/>
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="A" fc="MX"/>
              <FCDA ldInst="Meas" lnClass="MMXU" lnInst="1" doName="PhV" fc="MX"/>
            </DataSet>
            <ReportControl name="MeasurementsRCB" desc="Measurements every 2 s" datSet="Measurements" rptID="Measurements" confRev="1" buffered="false" bufTime="0" intgPd="2000">
              <TrgOps period="true" gi="true"/>
              <OptFields seqNum="true" timeStamp="true" dataSet="true" reasonCode="true" configRef="true"/>
              <RptEnabled max="2"/>
            </ReportControl>
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
            <DOI name="NamPlt">
              <DAI name="vendor"><Val>Summitronics</Val></DAI>
              <DAI name="d"><Val>Feeder 1 measurements</Val></DAI>
              <DAI name="configRev"><Val>1</Val></DAI>
              <DAI name="ldNs"><Val>IEC 61850-7-4:2007B</Val></DAI>
            </DOI>
          </LN0>
          <LN lnClass="LPHD" lnType="LPHD_Demo" inst="1" prefix="">
            <DOI name="PhyNam"><DAI name="vendor"><Val>Summitronics</Val></DAI><DAI name="model"><Val>Demo IED</Val></DAI></DOI>
            <DOI name="PhyHealth"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
          <LN lnClass="MMXU" lnType="MMXU_Demo" inst="1" prefix="" desc="Feeder measurements">
            <DOI name="Mod"><DAI name="stVal"><Val>on</Val></DAI><DAI name="ctlModel"><Val>status-only</Val></DAI></DOI>
            <DOI name="Beh"><DAI name="stVal"><Val>on</Val></DAI></DOI>
            <DOI name="Health"><DAI name="stVal"><Val>ok</Val></DAI></DOI>
          </LN>
        </LDevice>
      </Server>
    </AccessPoint>
  </IED>
  <DataTypeTemplates>
    <LNodeType id="LLN0_Demo" lnClass="LLN0">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="NamPlt" type="LPL_LD"/>
    </LNodeType>
    <LNodeType id="LPHD_Demo" lnClass="LPHD">
      <DO name="PhyNam" type="DPL_PhyNam"/>
      <DO name="PhyHealth" type="ENS_Health"/>
      <DO name="Proxy" type="SPS_Status"/>
    </LNodeType>
    <LNodeType id="PTOC_Demo" lnClass="PTOC">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Str" type="ACD_Start"/>
      <DO name="Op" type="ACT_Trip"/>
      <DO name="StrVal" type="ASG_Setting"/>
      <DO name="OpDlTmms" type="ING_Setting"/>
    </LNodeType>
    <LNodeType id="PTOC_Demo_Grouped" lnClass="PTOC">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Str" type="ACD_Start"/>
      <DO name="Op" type="ACT_Trip"/>
      <DO name="StrVal" type="ASG_Grouped"/>
      <DO name="OpDlTmms" type="ING_Grouped"/>
    </LNodeType>
    <LNodeType id="PTRC_Demo" lnClass="PTRC">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Tr" type="ACT_Trip"/>
    </LNodeType>
    <LNodeType id="CSWI_Demo_Sbo" lnClass="CSWI">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Pos" type="DPC_Sbo"/>
    </LNodeType>
    <LNodeType id="CSWI_Demo_Direct" lnClass="CSWI">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Pos" type="DPC_Direct"/>
    </LNodeType>
    <LNodeType id="CILO_Demo" lnClass="CILO">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="EnaOpn" type="SPS_Status"/>
      <DO name="EnaCls" type="SPS_Status"/>
    </LNodeType>
    <LNodeType id="XCBR_Demo" lnClass="XCBR">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Loc" type="SPS_Status"/>
      <DO name="OpCnt" type="INS_Count"/>
      <DO name="Pos" type="DPC_Status"/>
    </LNodeType>
    <LNodeType id="XSWI_Demo" lnClass="XSWI">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="Loc" type="SPS_Status"/>
      <DO name="OpCnt" type="INS_Count"/>
      <DO name="Pos" type="DPC_Status"/>
    </LNodeType>
    <LNodeType id="GGIO_Demo" lnClass="GGIO">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="SPCSO1" type="SPC_Direct"/>
      <DO name="Ind1" type="SPS_Status"/>
    </LNodeType>
    <LNodeType id="MMXU_Demo" lnClass="MMXU">
      <DO name="Mod" type="ENC_Mod"/>
      <DO name="Beh" type="ENS_Beh"/>
      <DO name="Health" type="ENS_Health"/>
      <DO name="TotW" type="MV_Float"/>
      <DO name="TotVAr" type="MV_Float"/>
      <DO name="TotPF" type="MV_Float"/>
      <DO name="Hz" type="MV_Float"/>
      <DO name="A" type="WYE_Phases"/>
      <DO name="PhV" type="WYE_Phases"/>
    </LNodeType>

    <DOType id="ENC_Mod" cdc="ENC">
      <DA name="stVal" bType="Enum" type="Beh" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
      <DA name="ctlModel" bType="Enum" type="CtlModels" fc="CF"/>
    </DOType>
    <DOType id="ENS_Beh" cdc="ENS">
      <DA name="stVal" bType="Enum" type="Beh" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="ENS_Health" cdc="ENS">
      <DA name="stVal" bType="Enum" type="HealthKind" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="LPL_LD" cdc="LPL">
      <DA name="vendor" bType="VisString255" fc="DC"/>
      <DA name="swRev" bType="VisString255" fc="DC"/>
      <DA name="d" bType="VisString255" fc="DC"/>
      <DA name="configRev" bType="VisString255" fc="DC"/>
      <DA name="ldNs" bType="VisString255" fc="EX"/>
    </DOType>
    <DOType id="DPL_PhyNam" cdc="DPL">
      <DA name="vendor" bType="VisString255" fc="DC"/>
      <DA name="swRev" bType="VisString255" fc="DC"/>
      <DA name="serNum" bType="VisString255" fc="DC"/>
      <DA name="model" bType="VisString255" fc="DC"/>
    </DOType>
    <DOType id="SPS_Status" cdc="SPS">
      <DA name="stVal" bType="BOOLEAN" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="INS_Count" cdc="INS">
      <DA name="stVal" bType="INT32" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="ACD_Start" cdc="ACD">
      <DA name="general" bType="BOOLEAN" fc="ST" dchg="true"/>
      <DA name="dirGeneral" bType="Enum" type="FaultDirection" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="ACT_Trip" cdc="ACT">
      <DA name="general" bType="BOOLEAN" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
    </DOType>
    <DOType id="ASG_Setting" cdc="ASG">
      <DA name="setMag" bType="Struct" type="AnalogueValue_Float" fc="SP" dchg="true"/>
      <DA name="d" bType="VisString255" fc="DC"/>
    </DOType>
    <DOType id="ING_Setting" cdc="ING">
      <DA name="setVal" bType="INT32" fc="SP" dchg="true"/>
      <DA name="d" bType="VisString255" fc="DC"/>
    </DOType>
    <!-- Settings in setting groups. libIEC61850 derives the SG attributes from SE ones. -->
    <DOType id="ASG_Grouped" cdc="ASG">
      <DA name="setMag" bType="Struct" type="AnalogueValue_Float" fc="SE" dchg="true"/>
      <DA name="d" bType="VisString255" fc="DC"/>
    </DOType>
    <DOType id="ING_Grouped" cdc="ING">
      <DA name="setVal" bType="INT32" fc="SE" dchg="true"/>
      <DA name="d" bType="VisString255" fc="DC"/>
    </DOType>
    <DOType id="MV_Float" cdc="MV">
      <DA name="mag" bType="Struct" type="AnalogueValue_Float" fc="MX" dchg="true"/>
      <DA name="q" bType="Quality" fc="MX" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="MX"/>
    </DOType>
    <DOType id="CMV_Float" cdc="CMV">
      <DA name="cVal" bType="Struct" type="Vector_Float" fc="MX" dchg="true"/>
      <DA name="q" bType="Quality" fc="MX" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="MX"/>
    </DOType>
    <DOType id="WYE_Phases" cdc="WYE">
      <SDO name="phsA" type="CMV_Float"/>
      <SDO name="phsB" type="CMV_Float"/>
      <SDO name="phsC" type="CMV_Float"/>
    </DOType>
    <DOType id="DPC_Status" cdc="DPC">
      <DA name="stVal" bType="Dbpos" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
      <DA name="ctlModel" bType="Enum" type="CtlModels" fc="CF"/>
    </DOType>
    <DOType id="DPC_Sbo" cdc="DPC">
      <DA name="origin" bType="Struct" type="Originator" fc="ST"/>
      <DA name="ctlNum" bType="INT8U" fc="ST"/>
      <DA name="stVal" bType="Dbpos" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
      <DA name="ctlModel" bType="Enum" type="CtlModels" fc="CF"/>
      <DA name="sboTimeout" bType="INT32U" fc="CF"/>
      <DA name="SBO" bType="VisString129" fc="CO"/>
      <DA name="Oper" bType="Struct" type="DPCOperate" fc="CO"/>
      <DA name="Cancel" bType="Struct" type="DPCCancel" fc="CO"/>
    </DOType>
    <DOType id="DPC_Direct" cdc="DPC">
      <DA name="origin" bType="Struct" type="Originator" fc="ST"/>
      <DA name="ctlNum" bType="INT8U" fc="ST"/>
      <DA name="stVal" bType="Dbpos" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
      <DA name="ctlModel" bType="Enum" type="CtlModels" fc="CF"/>
      <DA name="Oper" bType="Struct" type="DPCOperate" fc="CO"/>
    </DOType>
    <DOType id="SPC_Direct" cdc="SPC">
      <DA name="stVal" bType="BOOLEAN" fc="ST" dchg="true"/>
      <DA name="q" bType="Quality" fc="ST" qchg="true"/>
      <DA name="t" bType="Timestamp" fc="ST"/>
      <DA name="ctlModel" bType="Enum" type="CtlModels" fc="CF"/>
      <DA name="Oper" bType="Struct" type="SPCOperate" fc="CO"/>
    </DOType>

    <DAType id="AnalogueValue_Float">
      <BDA name="f" bType="FLOAT32"/>
    </DAType>
    <DAType id="Vector_Float">
      <BDA name="mag" bType="Struct" type="AnalogueValue_Float"/>
    </DAType>
    <DAType id="Originator">
      <BDA name="orCat" bType="Enum" type="OrCat"/>
      <BDA name="orIdent" bType="Octet64"/>
    </DAType>
    <DAType id="DPCOperate">
      <BDA name="ctlVal" bType="BOOLEAN"/>
      <BDA name="origin" bType="Struct" type="Originator"/>
      <BDA name="ctlNum" bType="INT8U"/>
      <BDA name="T" bType="Timestamp"/>
      <BDA name="Test" bType="BOOLEAN"/>
      <BDA name="Check" bType="Check"/>
    </DAType>
    <DAType id="DPCCancel">
      <BDA name="ctlVal" bType="BOOLEAN"/>
      <BDA name="origin" bType="Struct" type="Originator"/>
      <BDA name="ctlNum" bType="INT8U"/>
      <BDA name="T" bType="Timestamp"/>
      <BDA name="Test" bType="BOOLEAN"/>
    </DAType>
    <DAType id="SPCOperate">
      <BDA name="ctlVal" bType="BOOLEAN"/>
      <BDA name="origin" bType="Struct" type="Originator"/>
      <BDA name="ctlNum" bType="INT8U"/>
      <BDA name="T" bType="Timestamp"/>
      <BDA name="Test" bType="BOOLEAN"/>
      <BDA name="Check" bType="Check"/>
    </DAType>

    <EnumType id="Beh">
      <EnumVal ord="1">on</EnumVal>
      <EnumVal ord="2">on-blocked</EnumVal>
      <EnumVal ord="3">test</EnumVal>
      <EnumVal ord="4">test/blocked</EnumVal>
      <EnumVal ord="5">off</EnumVal>
    </EnumType>
    <EnumType id="HealthKind">
      <EnumVal ord="1">ok</EnumVal>
      <EnumVal ord="2">warning</EnumVal>
      <EnumVal ord="3">alarm</EnumVal>
    </EnumType>
    <EnumType id="CtlModels">
      <EnumVal ord="0">status-only</EnumVal>
      <EnumVal ord="1">direct-with-normal-security</EnumVal>
      <EnumVal ord="2">sbo-with-normal-security</EnumVal>
      <EnumVal ord="3">direct-with-enhanced-security</EnumVal>
      <EnumVal ord="4">sbo-with-enhanced-security</EnumVal>
    </EnumType>
    <EnumType id="OrCat">
      <EnumVal ord="0">not-supported</EnumVal>
      <EnumVal ord="1">bay-control</EnumVal>
      <EnumVal ord="2">station-control</EnumVal>
      <EnumVal ord="3">remote-control</EnumVal>
      <EnumVal ord="4">automatic-bay</EnumVal>
      <EnumVal ord="5">automatic-station</EnumVal>
      <EnumVal ord="6">automatic-remote</EnumVal>
      <EnumVal ord="7">maintenance</EnumVal>
      <EnumVal ord="8">process</EnumVal>
    </EnumType>
    <EnumType id="FaultDirection">
      <EnumVal ord="0">unknown</EnumVal>
      <EnumVal ord="1">forward</EnumVal>
      <EnumVal ord="2">backward</EnumVal>
      <EnumVal ord="3">both</EnumVal>
    </EnumType>
  </DataTypeTemplates>
</SCL>
