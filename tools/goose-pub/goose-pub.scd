<?xml version="1.0" encoding="UTF-8"?>
<!-- The publisher of goose_pub.c as an SCD; goose-pub.pcap is what it sends, captured on lo by the capture mode of iec61850d. -->
<SCL xmlns="http://www.iec.ch/61850/2003/SCL" version="2007" revision="B" release="4">
  <Header id="GooseTest" version="1" revision="0"/>
  <Communication>
    <SubNetwork name="StationBus" type="8-MMS">
      <ConnectedAP iedName="E01_P1" apName="AP1">
        <Address>
          <P type="IP">192.168.10.11</P>
        </Address>
        <GSE ldInst="PROT" cbName="gcbTrip">
          <Address>
            <P type="MAC-Address">01-0C-CD-01-00-10</P>
            <P type="APPID">3001</P>
            <P type="VLAN-ID">00A</P>
            <P type="VLAN-PRIORITY">4</P>
          </Address>
        </GSE>
        <GSE ldInst="PROT" cbName="gcbStatus">
          <Address>
            <P type="MAC-Address">01-0C-CD-01-00-11</P>
            <P type="APPID">3002</P>
          </Address>
        </GSE>
      </ConnectedAP>
    </SubNetwork>
  </Communication>
  <IED name="E01_P1" manufacturer="Summitronics" type="Test">
    <AccessPoint name="AP1">
      <Server>
        <Authentication/>
        <LDevice inst="PROT">
          <LN0 lnClass="LLN0" inst="" lnType="LLN0_T">
            <DataSet name="dsTrip">
              <FCDA ldInst="PROT" lnClass="XCBR" lnInst="1" doName="Pos" daName="stVal" fc="ST"/>
              <FCDA ldInst="PROT" lnClass="XCBR" lnInst="1" doName="Pos" daName="q" fc="ST"/>
              <FCDA ldInst="PROT" lnClass="XCBR" lnInst="1" doName="Pos" daName="t" fc="ST"/>
              <FCDA ldInst="PROT" lnClass="MMXU" lnInst="1" doName="PhV" daName="phsA.cVal.mag.f" fc="MX"/>
              <FCDA ldInst="PROT" lnClass="PTRC" lnInst="1" doName="Tr" daName="general" fc="ST"/>
              <FCDA ldInst="PROT" lnClass="GGIO" lnInst="1" doName="Ind1" fc="ST"/>
              <FCDA ldInst="PROT" lnClass="GGIO" lnInst="1" doName="IntIn1" daName="stVal" fc="ST"/>
            </DataSet>
            <DataSet name="dsStatus">
              <FCDA ldInst="PROT" lnClass="XCBR" lnInst="1" doName="Pos" daName="stVal" fc="ST"/>
            </DataSet>
            <GSEControl name="gcbTrip" datSet="dsTrip" appID="E01_P1_Trip" confRev="2" type="GOOSE"/>
            <GSEControl name="gcbStatus" datSet="dsStatus" appID="E01_P1_Status" confRev="1" type="GOOSE"/>
          </LN0>
        </LDevice>
      </Server>
    </AccessPoint>
  </IED>
  <DataTypeTemplates>
    <LNodeType id="LLN0_T" lnClass="LLN0">
      <DO name="Beh" type="ENS_T"/>
    </LNodeType>
    <DOType id="ENS_T" cdc="ENS">
      <DA name="stVal" bType="Enum" type="Beh_E" fc="ST"/>
    </DOType>
    <EnumType id="Beh_E">
      <EnumVal ord="1">on</EnumVal>
    </EnumType>
  </DataTypeTemplates>
</SCL>
