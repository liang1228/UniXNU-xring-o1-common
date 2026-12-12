/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Ktz8866O81aCurveCore.h — Pure C11 Freestanding O81A Dual-KTZ8866A Exponential
 * Compensation LUT & Anti-HBM Normal-Range Cap (Plan C Module 0D).
 *
 * Verbatim table extracted from Android MiCode violin-v-oss:
 *   references/violin-v-oss/graphics/dpu/litexdm/src/connector/panel/panel_backlight_ktz8866.h
 *   references/violin-v-oss/xring-modules/drivers/display/dpu/dsi/backlight_ktz8866.c (normal_max=1433 -> reg=1930)
 */
#ifndef VIOLIN_KTZ8866_O81A_CURVE_CORE_H
#define VIOLIN_KTZ8866_O81A_CURVE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KTZ8866_O81A_LUT_LEN           2048u
#define KTZ8866_O81A_NORMAL_MAX_IDX    1433u /* Android O81A normal 100% cap (500 nits) */
#define KTZ8866_O81A_NORMAL_MAX_REG    1930u /* mi_bl_level_remap_o81a[1433] */
#define KTZ8866_O81A_HBM_MAX_IDX       2047u
#define KTZ8866_O81A_HBM_MAX_REG       2047u
#define KTZ8866_O81A_NITS_MIN          2u
#define KTZ8866_O81A_NITS_MAX          500u

static const uint16_t kKtz8866O81aRemap[KTZ8866_O81A_LUT_LEN] = {
       0u,   10u,   20u,   30u,   40u,   50u,   63u,  124u,  175u,  219u,  258u,  293u,  324u,  353u,  380u,  404u,
     427u,  448u,  468u,  487u,  505u,  522u,  538u,  553u,  568u,  582u,  596u,  609u,  621u,  633u,  645u,  656u,
     667u,  677u,  687u,  697u,  707u,  716u,  725u,  734u,  742u,  751u,  759u,  767u,  774u,  782u,  789u,  797u,
     804u,  811u,  818u,  824u,  831u,  837u,  843u,  850u,  856u,  862u,  867u,  873u,  879u,  884u,  890u,  895u,
     900u,  906u,  911u,  916u,  921u,  926u,  930u,  935u,  940u,  944u,  949u,  953u,  958u,  962u,  967u,  971u,
     975u,  979u,  983u,  987u,  991u,  995u,  999u, 1003u, 1007u, 1011u, 1014u, 1018u, 1022u, 1025u, 1029u, 1032u,
    1036u, 1039u, 1043u, 1046u, 1049u, 1053u, 1056u, 1059u, 1062u, 1066u, 1069u, 1072u, 1075u, 1078u, 1081u, 1084u,
    1087u, 1090u, 1093u, 1096u, 1099u, 1102u, 1104u, 1107u, 1110u, 1113u, 1115u, 1118u, 1121u, 1124u, 1126u, 1129u,
    1131u, 1134u, 1137u, 1139u, 1142u, 1144u, 1147u, 1149u, 1152u, 1154u, 1156u, 1159u, 1161u, 1164u, 1166u, 1168u,
    1171u, 1173u, 1175u, 1177u, 1180u, 1182u, 1184u, 1186u, 1188u, 1191u, 1193u, 1195u, 1197u, 1199u, 1201u, 1203u,
    1205u, 1208u, 1210u, 1212u, 1214u, 1216u, 1218u, 1220u, 1222u, 1224u, 1226u, 1228u, 1229u, 1231u, 1233u, 1235u,
    1237u, 1239u, 1241u, 1243u, 1244u, 1246u, 1248u, 1250u, 1252u, 1254u, 1255u, 1257u, 1259u, 1261u, 1262u, 1264u,
    1266u, 1268u, 1269u, 1271u, 1273u, 1274u, 1276u, 1278u, 1279u, 1281u, 1283u, 1284u, 1286u, 1288u, 1289u, 1291u,
    1292u, 1294u, 1296u, 1297u, 1299u, 1300u, 1302u, 1303u, 1305u, 1306u, 1308u, 1309u, 1311u, 1312u, 1314u, 1315u,
    1317u, 1318u, 1320u, 1321u, 1323u, 1324u, 1326u, 1327u, 1329u, 1330u, 1331u, 1333u, 1334u, 1336u, 1337u, 1338u,
    1340u, 1341u, 1342u, 1344u, 1345u, 1347u, 1348u, 1349u, 1351u, 1352u, 1353u, 1355u, 1356u, 1357u, 1358u, 1360u,
    1361u, 1362u, 1364u, 1365u, 1366u, 1367u, 1369u, 1370u, 1371u, 1373u, 1374u, 1375u, 1376u, 1377u, 1379u, 1380u,
    1381u, 1382u, 1384u, 1385u, 1386u, 1387u, 1388u, 1390u, 1391u, 1392u, 1393u, 1394u, 1395u, 1397u, 1398u, 1399u,
    1400u, 1401u, 1402u, 1403u, 1405u, 1406u, 1407u, 1408u, 1409u, 1410u, 1411u, 1412u, 1414u, 1415u, 1416u, 1417u,
    1418u, 1419u, 1420u, 1421u, 1422u, 1423u, 1424u, 1425u, 1426u, 1428u, 1429u, 1430u, 1431u, 1432u, 1433u, 1434u,
    1435u, 1436u, 1437u, 1438u, 1439u, 1440u, 1441u, 1442u, 1443u, 1444u, 1445u, 1446u, 1447u, 1448u, 1449u, 1450u,
    1451u, 1452u, 1453u, 1454u, 1455u, 1456u, 1457u, 1458u, 1459u, 1460u, 1461u, 1462u, 1463u, 1464u, 1464u, 1465u,
    1466u, 1467u, 1468u, 1469u, 1470u, 1471u, 1472u, 1473u, 1474u, 1475u, 1476u, 1477u, 1477u, 1478u, 1479u, 1480u,
    1481u, 1482u, 1483u, 1484u, 1485u, 1485u, 1486u, 1487u, 1488u, 1489u, 1490u, 1491u, 1492u, 1492u, 1493u, 1494u,
    1495u, 1496u, 1497u, 1498u, 1499u, 1499u, 1500u, 1501u, 1502u, 1503u, 1504u, 1504u, 1505u, 1506u, 1507u, 1508u,
    1509u, 1509u, 1510u, 1511u, 1512u, 1513u, 1513u, 1514u, 1515u, 1516u, 1517u, 1518u, 1518u, 1519u, 1520u, 1521u,
    1522u, 1522u, 1523u, 1524u, 1525u, 1525u, 1526u, 1527u, 1528u, 1529u, 1529u, 1530u, 1531u, 1532u, 1532u, 1533u,
    1534u, 1535u, 1536u, 1536u, 1537u, 1538u, 1539u, 1539u, 1540u, 1541u, 1542u, 1542u, 1543u, 1544u, 1545u, 1545u,
    1546u, 1547u, 1547u, 1548u, 1549u, 1550u, 1550u, 1551u, 1552u, 1553u, 1553u, 1554u, 1555u, 1555u, 1556u, 1557u,
    1558u, 1558u, 1559u, 1560u, 1560u, 1561u, 1562u, 1563u, 1563u, 1564u, 1565u, 1565u, 1566u, 1567u, 1567u, 1568u,
    1569u, 1569u, 1570u, 1571u, 1572u, 1572u, 1573u, 1574u, 1574u, 1575u, 1576u, 1576u, 1577u, 1578u, 1578u, 1579u,
    1580u, 1580u, 1581u, 1582u, 1582u, 1583u, 1584u, 1584u, 1585u, 1586u, 1586u, 1587u, 1587u, 1588u, 1589u, 1589u,
    1590u, 1591u, 1591u, 1592u, 1593u, 1593u, 1594u, 1595u, 1595u, 1596u, 1596u, 1597u, 1598u, 1598u, 1599u, 1600u,
    1600u, 1601u, 1601u, 1602u, 1603u, 1603u, 1604u, 1605u, 1605u, 1606u, 1606u, 1607u, 1608u, 1608u, 1609u, 1609u,
    1610u, 1611u, 1611u, 1612u, 1612u, 1613u, 1614u, 1614u, 1615u, 1615u, 1616u, 1617u, 1617u, 1618u, 1618u, 1619u,
    1620u, 1620u, 1621u, 1621u, 1622u, 1623u, 1623u, 1624u, 1624u, 1625u, 1625u, 1626u, 1627u, 1627u, 1628u, 1628u,
    1629u, 1630u, 1630u, 1631u, 1631u, 1632u, 1632u, 1633u, 1633u, 1634u, 1635u, 1635u, 1636u, 1636u, 1637u, 1637u,
    1638u, 1639u, 1639u, 1640u, 1640u, 1641u, 1641u, 1642u, 1642u, 1643u, 1644u, 1644u, 1645u, 1645u, 1646u, 1646u,
    1647u, 1647u, 1648u, 1648u, 1649u, 1649u, 1650u, 1651u, 1651u, 1652u, 1652u, 1653u, 1653u, 1654u, 1654u, 1655u,
    1655u, 1656u, 1656u, 1657u, 1657u, 1658u, 1659u, 1659u, 1660u, 1660u, 1661u, 1661u, 1662u, 1662u, 1663u, 1663u,
    1664u, 1664u, 1665u, 1665u, 1666u, 1666u, 1667u, 1667u, 1668u, 1668u, 1669u, 1669u, 1670u, 1670u, 1671u, 1671u,
    1672u, 1672u, 1673u, 1673u, 1674u, 1674u, 1675u, 1675u, 1676u, 1676u, 1677u, 1677u, 1678u, 1678u, 1679u, 1679u,
    1680u, 1680u, 1681u, 1681u, 1682u, 1682u, 1683u, 1683u, 1684u, 1684u, 1685u, 1685u, 1686u, 1686u, 1687u, 1687u,
    1688u, 1688u, 1689u, 1689u, 1689u, 1690u, 1690u, 1691u, 1691u, 1692u, 1692u, 1693u, 1693u, 1694u, 1694u, 1695u,
    1695u, 1696u, 1696u, 1697u, 1697u, 1697u, 1698u, 1698u, 1699u, 1699u, 1700u, 1700u, 1701u, 1701u, 1702u, 1702u,
    1703u, 1703u, 1703u, 1704u, 1704u, 1705u, 1705u, 1706u, 1706u, 1707u, 1707u, 1708u, 1708u, 1708u, 1709u, 1709u,
    1710u, 1710u, 1711u, 1711u, 1712u, 1712u, 1712u, 1713u, 1713u, 1714u, 1714u, 1715u, 1715u, 1716u, 1716u, 1716u,
    1717u, 1717u, 1718u, 1718u, 1719u, 1719u, 1720u, 1720u, 1720u, 1721u, 1721u, 1722u, 1722u, 1723u, 1723u, 1723u,
    1724u, 1724u, 1725u, 1725u, 1726u, 1726u, 1726u, 1727u, 1727u, 1728u, 1728u, 1729u, 1729u, 1729u, 1730u, 1730u,
    1731u, 1731u, 1731u, 1732u, 1732u, 1733u, 1733u, 1734u, 1734u, 1734u, 1735u, 1735u, 1736u, 1736u, 1736u, 1737u,
    1737u, 1738u, 1738u, 1739u, 1739u, 1739u, 1740u, 1740u, 1741u, 1741u, 1741u, 1742u, 1742u, 1743u, 1743u, 1743u,
    1744u, 1744u, 1745u, 1745u, 1745u, 1746u, 1746u, 1747u, 1747u, 1747u, 1748u, 1748u, 1749u, 1749u, 1749u, 1750u,
    1750u, 1751u, 1751u, 1751u, 1752u, 1752u, 1753u, 1753u, 1753u, 1754u, 1754u, 1755u, 1755u, 1755u, 1756u, 1756u,
    1757u, 1757u, 1757u, 1758u, 1758u, 1758u, 1759u, 1759u, 1760u, 1760u, 1760u, 1761u, 1761u, 1762u, 1762u, 1762u,
    1763u, 1763u, 1763u, 1764u, 1764u, 1765u, 1765u, 1765u, 1766u, 1766u, 1766u, 1767u, 1767u, 1768u, 1768u, 1768u,
    1769u, 1769u, 1769u, 1770u, 1770u, 1771u, 1771u, 1771u, 1772u, 1772u, 1772u, 1773u, 1773u, 1774u, 1774u, 1774u,
    1775u, 1775u, 1775u, 1776u, 1776u, 1777u, 1777u, 1777u, 1778u, 1778u, 1778u, 1779u, 1779u, 1779u, 1780u, 1780u,
    1781u, 1781u, 1781u, 1782u, 1782u, 1782u, 1783u, 1783u, 1783u, 1784u, 1784u, 1784u, 1785u, 1785u, 1786u, 1786u,
    1786u, 1787u, 1787u, 1787u, 1788u, 1788u, 1788u, 1789u, 1789u, 1789u, 1790u, 1790u, 1790u, 1791u, 1791u, 1792u,
    1792u, 1792u, 1793u, 1793u, 1793u, 1794u, 1794u, 1794u, 1795u, 1795u, 1795u, 1796u, 1796u, 1796u, 1797u, 1797u,
    1797u, 1798u, 1798u, 1798u, 1799u, 1799u, 1799u, 1800u, 1800u, 1801u, 1801u, 1801u, 1802u, 1802u, 1802u, 1803u,
    1803u, 1803u, 1804u, 1804u, 1804u, 1805u, 1805u, 1805u, 1806u, 1806u, 1806u, 1807u, 1807u, 1807u, 1808u, 1808u,
    1808u, 1809u, 1809u, 1809u, 1810u, 1810u, 1810u, 1811u, 1811u, 1811u, 1812u, 1812u, 1812u, 1813u, 1813u, 1813u,
    1814u, 1814u, 1814u, 1815u, 1815u, 1815u, 1815u, 1816u, 1816u, 1816u, 1817u, 1817u, 1817u, 1818u, 1818u, 1818u,
    1819u, 1819u, 1819u, 1820u, 1820u, 1820u, 1821u, 1821u, 1821u, 1822u, 1822u, 1822u, 1823u, 1823u, 1823u, 1824u,
    1824u, 1824u, 1824u, 1825u, 1825u, 1825u, 1826u, 1826u, 1826u, 1827u, 1827u, 1827u, 1828u, 1828u, 1828u, 1829u,
    1829u, 1829u, 1829u, 1830u, 1830u, 1830u, 1831u, 1831u, 1831u, 1832u, 1832u, 1832u, 1833u, 1833u, 1833u, 1834u,
    1834u, 1834u, 1834u, 1835u, 1835u, 1835u, 1836u, 1836u, 1836u, 1837u, 1837u, 1837u, 1837u, 1838u, 1838u, 1838u,
    1839u, 1839u, 1839u, 1840u, 1840u, 1840u, 1841u, 1841u, 1841u, 1841u, 1842u, 1842u, 1842u, 1843u, 1843u, 1843u,
    1844u, 1844u, 1844u, 1844u, 1845u, 1845u, 1845u, 1846u, 1846u, 1846u, 1846u, 1847u, 1847u, 1847u, 1848u, 1848u,
    1848u, 1849u, 1849u, 1849u, 1849u, 1850u, 1850u, 1850u, 1851u, 1851u, 1851u, 1851u, 1852u, 1852u, 1852u, 1853u,
    1853u, 1853u, 1854u, 1854u, 1854u, 1854u, 1855u, 1855u, 1855u, 1856u, 1856u, 1856u, 1856u, 1857u, 1857u, 1857u,
    1858u, 1858u, 1858u, 1858u, 1859u, 1859u, 1859u, 1860u, 1860u, 1860u, 1860u, 1861u, 1861u, 1861u, 1862u, 1862u,
    1862u, 1862u, 1863u, 1863u, 1863u, 1864u, 1864u, 1864u, 1864u, 1865u, 1865u, 1865u, 1865u, 1866u, 1866u, 1866u,
    1867u, 1867u, 1867u, 1867u, 1868u, 1868u, 1868u, 1869u, 1869u, 1869u, 1869u, 1870u, 1870u, 1870u, 1870u, 1871u,
    1871u, 1871u, 1872u, 1872u, 1872u, 1872u, 1873u, 1873u, 1873u, 1873u, 1874u, 1874u, 1874u, 1875u, 1875u, 1875u,
    1875u, 1876u, 1876u, 1876u, 1876u, 1877u, 1877u, 1877u, 1878u, 1878u, 1878u, 1878u, 1879u, 1879u, 1879u, 1879u,
    1880u, 1880u, 1880u, 1880u, 1881u, 1881u, 1881u, 1882u, 1882u, 1882u, 1882u, 1883u, 1883u, 1883u, 1883u, 1884u,
    1884u, 1884u, 1884u, 1885u, 1885u, 1885u, 1886u, 1886u, 1886u, 1886u, 1887u, 1887u, 1887u, 1887u, 1888u, 1888u,
    1888u, 1888u, 1889u, 1889u, 1889u, 1889u, 1890u, 1890u, 1890u, 1890u, 1891u, 1891u, 1891u, 1892u, 1892u, 1892u,
    1892u, 1893u, 1893u, 1893u, 1893u, 1894u, 1894u, 1894u, 1894u, 1895u, 1895u, 1895u, 1895u, 1896u, 1896u, 1896u,
    1896u, 1897u, 1897u, 1897u, 1897u, 1898u, 1898u, 1898u, 1898u, 1899u, 1899u, 1899u, 1899u, 1900u, 1900u, 1900u,
    1900u, 1901u, 1901u, 1901u, 1901u, 1902u, 1902u, 1902u, 1902u, 1903u, 1903u, 1903u, 1903u, 1904u, 1904u, 1904u,
    1904u, 1905u, 1905u, 1905u, 1905u, 1906u, 1906u, 1906u, 1906u, 1907u, 1907u, 1907u, 1907u, 1908u, 1908u, 1908u,
    1908u, 1909u, 1909u, 1909u, 1909u, 1910u, 1910u, 1910u, 1910u, 1911u, 1911u, 1911u, 1911u, 1912u, 1912u, 1912u,
    1912u, 1913u, 1913u, 1913u, 1913u, 1913u, 1914u, 1914u, 1914u, 1914u, 1915u, 1915u, 1915u, 1915u, 1916u, 1916u,
    1916u, 1916u, 1917u, 1917u, 1917u, 1917u, 1918u, 1918u, 1918u, 1918u, 1919u, 1919u, 1919u, 1919u, 1919u, 1920u,
    1920u, 1920u, 1920u, 1921u, 1921u, 1921u, 1921u, 1922u, 1922u, 1922u, 1922u, 1923u, 1923u, 1923u, 1923u, 1923u,
    1924u, 1924u, 1924u, 1924u, 1925u, 1925u, 1925u, 1925u, 1926u, 1926u, 1926u, 1926u, 1927u, 1927u, 1927u, 1927u,
    1927u, 1928u, 1928u, 1928u, 1928u, 1929u, 1929u, 1929u, 1929u, 1930u, 1930u, 1930u, 1930u, 1930u, 1931u, 1931u,
    1931u, 1931u, 1932u, 1932u, 1932u, 1932u, 1932u, 1933u, 1933u, 1933u, 1933u, 1934u, 1934u, 1934u, 1934u, 1935u,
    1935u, 1935u, 1935u, 1935u, 1936u, 1936u, 1936u, 1936u, 1937u, 1937u, 1937u, 1937u, 1937u, 1938u, 1938u, 1938u,
    1938u, 1939u, 1939u, 1939u, 1939u, 1939u, 1940u, 1940u, 1940u, 1940u, 1941u, 1941u, 1941u, 1941u, 1941u, 1942u,
    1942u, 1942u, 1942u, 1943u, 1943u, 1943u, 1943u, 1943u, 1944u, 1944u, 1944u, 1944u, 1945u, 1945u, 1945u, 1945u,
    1945u, 1946u, 1946u, 1946u, 1946u, 1947u, 1947u, 1947u, 1947u, 1947u, 1948u, 1948u, 1948u, 1948u, 1948u, 1949u,
    1949u, 1949u, 1949u, 1950u, 1950u, 1950u, 1950u, 1950u, 1951u, 1951u, 1951u, 1951u, 1952u, 1952u, 1952u, 1952u,
    1952u, 1953u, 1953u, 1953u, 1953u, 1953u, 1954u, 1954u, 1954u, 1954u, 1955u, 1955u, 1955u, 1955u, 1955u, 1956u,
    1956u, 1956u, 1956u, 1956u, 1957u, 1957u, 1957u, 1957u, 1957u, 1958u, 1958u, 1958u, 1958u, 1959u, 1959u, 1959u,
    1959u, 1959u, 1960u, 1960u, 1960u, 1960u, 1960u, 1961u, 1961u, 1961u, 1961u, 1961u, 1962u, 1962u, 1962u, 1962u,
    1963u, 1963u, 1963u, 1963u, 1963u, 1964u, 1964u, 1964u, 1964u, 1964u, 1965u, 1965u, 1965u, 1965u, 1965u, 1966u,
    1966u, 1966u, 1966u, 1966u, 1967u, 1967u, 1967u, 1967u, 1967u, 1968u, 1968u, 1968u, 1968u, 1968u, 1969u, 1969u,
    1969u, 1969u, 1970u, 1970u, 1970u, 1970u, 1970u, 1971u, 1971u, 1971u, 1971u, 1971u, 1972u, 1972u, 1972u, 1972u,
    1972u, 1973u, 1973u, 1973u, 1973u, 1973u, 1974u, 1974u, 1974u, 1974u, 1974u, 1975u, 1975u, 1975u, 1975u, 1975u,
    1976u, 1976u, 1976u, 1976u, 1976u, 1977u, 1977u, 1977u, 1977u, 1977u, 1978u, 1978u, 1978u, 1978u, 1978u, 1979u,
    1979u, 1979u, 1979u, 1979u, 1980u, 1980u, 1980u, 1980u, 1980u, 1981u, 1981u, 1981u, 1981u, 1981u, 1982u, 1982u,
    1982u, 1982u, 1982u, 1982u, 1983u, 1983u, 1983u, 1983u, 1983u, 1984u, 1984u, 1984u, 1984u, 1984u, 1985u, 1985u,
    1985u, 1985u, 1985u, 1986u, 1986u, 1986u, 1986u, 1986u, 1987u, 1987u, 1987u, 1987u, 1987u, 1988u, 1988u, 1988u,
    1988u, 1988u, 1989u, 1989u, 1989u, 1989u, 1989u, 1989u, 1990u, 1990u, 1990u, 1990u, 1990u, 1991u, 1991u, 1991u,
    1991u, 1991u, 1992u, 1992u, 1992u, 1992u, 1992u, 1993u, 1993u, 1993u, 1993u, 1993u, 1993u, 1994u, 1994u, 1994u,
    1994u, 1994u, 1995u, 1995u, 1995u, 1995u, 1995u, 1996u, 1996u, 1996u, 1996u, 1996u, 1996u, 1997u, 1997u, 1997u,
    1997u, 1997u, 1998u, 1998u, 1998u, 1998u, 1998u, 1999u, 1999u, 1999u, 1999u, 1999u, 1999u, 2000u, 2000u, 2000u,
    2000u, 2000u, 2001u, 2001u, 2001u, 2001u, 2001u, 2002u, 2002u, 2002u, 2002u, 2002u, 2002u, 2003u, 2003u, 2003u,
    2003u, 2003u, 2004u, 2004u, 2004u, 2004u, 2004u, 2004u, 2005u, 2005u, 2005u, 2005u, 2005u, 2006u, 2006u, 2006u,
    2006u, 2006u, 2006u, 2007u, 2007u, 2007u, 2007u, 2007u, 2008u, 2008u, 2008u, 2008u, 2008u, 2008u, 2009u, 2009u,
    2009u, 2009u, 2009u, 2010u, 2010u, 2010u, 2010u, 2010u, 2010u, 2011u, 2011u, 2011u, 2011u, 2011u, 2012u, 2012u,
    2012u, 2012u, 2012u, 2012u, 2013u, 2013u, 2013u, 2013u, 2013u, 2013u, 2014u, 2014u, 2014u, 2014u, 2014u, 2015u,
    2015u, 2015u, 2015u, 2015u, 2015u, 2016u, 2016u, 2016u, 2016u, 2016u, 2016u, 2017u, 2017u, 2017u, 2017u, 2017u,
    2018u, 2018u, 2018u, 2018u, 2018u, 2018u, 2019u, 2019u, 2019u, 2019u, 2019u, 2019u, 2020u, 2020u, 2020u, 2020u,
    2020u, 2021u, 2021u, 2021u, 2021u, 2021u, 2021u, 2022u, 2022u, 2022u, 2022u, 2022u, 2022u, 2023u, 2023u, 2023u,
    2023u, 2023u, 2023u, 2024u, 2024u, 2024u, 2024u, 2024u, 2025u, 2025u, 2025u, 2025u, 2025u, 2025u, 2026u, 2026u,
    2026u, 2026u, 2026u, 2026u, 2027u, 2027u, 2027u, 2027u, 2027u, 2027u, 2028u, 2028u, 2028u, 2028u, 2028u, 2028u,
    2029u, 2029u, 2029u, 2029u, 2029u, 2029u, 2030u, 2030u, 2030u, 2030u, 2030u, 2030u, 2031u, 2031u, 2031u, 2031u,
    2031u, 2032u, 2032u, 2032u, 2032u, 2032u, 2032u, 2033u, 2033u, 2033u, 2033u, 2033u, 2033u, 2034u, 2034u, 2034u,
    2034u, 2034u, 2034u, 2035u, 2035u, 2035u, 2035u, 2035u, 2035u, 2036u, 2036u, 2036u, 2036u, 2036u, 2036u, 2037u,
    2037u, 2037u, 2037u, 2037u, 2037u, 2038u, 2038u, 2038u, 2038u, 2038u, 2038u, 2039u, 2039u, 2039u, 2039u, 2039u,
    2039u, 2040u, 2040u, 2040u, 2040u, 2040u, 2040u, 2040u, 2041u, 2041u, 2041u, 2041u, 2041u, 2041u, 2042u, 2042u,
    2042u, 2042u, 2042u, 2042u, 2043u, 2043u, 2043u, 2043u, 2043u, 2043u, 2044u, 2044u, 2044u, 2044u, 2044u, 2044u,
    2045u, 2045u, 2045u, 2045u, 2045u, 2045u, 2046u, 2046u, 2046u, 2046u, 2046u, 2046u, 2047u, 2047u, 2047u, 2047u,
};

static inline uint16_t
ktz8866_o81a_max_reg(bool allow_hbm)
{
    return allow_hbm ? KTZ8866_O81A_HBM_MAX_REG : KTZ8866_O81A_NORMAL_MAX_REG;
}

static inline uint16_t
ktz8866_o81a_clamp_raw_level(uint32_t raw, bool allow_hbm)
{
    uint16_t cap = ktz8866_o81a_max_reg(allow_hbm);
    return (raw > (uint32_t)cap) ? cap : (uint16_t)raw;
}

/* Map signed 16.16 fixed-point linear nits (0..500<<16) -> exponential KTZ8866A 11-bit register.
 * Normal mode (allow_hbm=false) maps 0..500 nits -> LUT index 0..1433 -> reg 0..1930,
 * matching Android O81A normal brightness range and preventing outdoor HBM (1931..2047) overdrive. */
static inline uint16_t
ktz8866_o81a_nits1616_to_level(int32_t nits1616, bool allow_hbm)
{
    if (nits1616 <= 0) {
        return 0u;
    }
    const uint32_t max_idx = allow_hbm ? KTZ8866_O81A_HBM_MAX_IDX : KTZ8866_O81A_NORMAL_MAX_IDX;
    const uint64_t max1616 = ((uint64_t)KTZ8866_O81A_NITS_MAX) << 16;
    const uint64_t v = (uint64_t)(uint32_t)nits1616;
    if (v >= max1616) {
        return kKtz8866O81aRemap[max_idx];
    }
    uint64_t idx = (v * (uint64_t)max_idx + (max1616 / 2u)) / max1616;
    if (idx < 1u) {
        idx = 1u;
    }
    if (idx > (uint64_t)max_idx) {
        idx = (uint64_t)max_idx;
    }
    return kKtz8866O81aRemap[(uint32_t)idx];
}

/* Inverse lookup: KTZ8866A 11-bit hardware register -> closest linear index in [0..max_idx]. */
static inline uint32_t
ktz8866_o81a_level_to_linear_idx(uint16_t reg_level, bool allow_hbm)
{
    if (reg_level == 0u) {
        return 0u;
    }
    const uint32_t max_idx = allow_hbm ? KTZ8866_O81A_HBM_MAX_IDX : KTZ8866_O81A_NORMAL_MAX_IDX;
    const uint16_t max_reg = kKtz8866O81aRemap[max_idx];
    if (reg_level >= max_reg) {
        return max_idx;
    }
    uint32_t lo = 0u;
    uint32_t hi = max_idx;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (kKtz8866O81aRemap[mid] < reg_level) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo > 0u) {
        uint16_t cur_v = kKtz8866O81aRemap[lo];
        uint16_t prv_v = kKtz8866O81aRemap[lo - 1u];
        if ((uint32_t)(cur_v - reg_level) > (uint32_t)(reg_level - prv_v)) {
            return lo - 1u;
        }
    }
    return lo;
}

static inline uint32_t
ktz8866_o81a_level_to_millinits(uint16_t reg_level, bool allow_hbm)
{
    if (reg_level == 0u) {
        return 0u;
    }
    const uint32_t max_idx = allow_hbm ? KTZ8866_O81A_HBM_MAX_IDX : KTZ8866_O81A_NORMAL_MAX_IDX;
    const uint32_t idx = ktz8866_o81a_level_to_linear_idx(reg_level, allow_hbm);
    const uint64_t max_mn = (uint64_t)KTZ8866_O81A_NITS_MAX * 1000u;
    uint64_t mn = ((uint64_t)idx * max_mn + (max_idx / 2u)) / (uint64_t)max_idx;
    if (mn < (uint64_t)KTZ8866_O81A_NITS_MIN * 1000u) {
        mn = (uint64_t)KTZ8866_O81A_NITS_MIN * 1000u;
    }
    if (mn > max_mn) {
        mn = max_mn;
    }
    return (uint32_t)mn;
}

static inline int32_t
ktz8866_o81a_level_to_nits1616(uint16_t reg_level, bool allow_hbm)
{
    if (reg_level == 0u) {
        return 0;
    }
    const uint32_t max_idx = allow_hbm ? KTZ8866_O81A_HBM_MAX_IDX : KTZ8866_O81A_NORMAL_MAX_IDX;
    const uint32_t idx = ktz8866_o81a_level_to_linear_idx(reg_level, allow_hbm);
    const uint64_t max1616 = ((uint64_t)KTZ8866_O81A_NITS_MAX) << 16;
    uint64_t v = ((uint64_t)idx * max1616 + (max_idx / 2u)) / (uint64_t)max_idx;
    return (int32_t)v;
}

/* Built-in 10-check freestanding selftest (zero MMIO/I2C) */
static inline int
ktz8866_o81a_run_selftest(uint32_t *out_passed)
{
    uint32_t p = 0u;
    /* 1. Zero & negative nits -> 0 */
    if (ktz8866_o81a_nits1616_to_level(0, false) != 0u ||
        ktz8866_o81a_nits1616_to_level(-65536, false) != 0u) {
        return -1;
    }
    p++;

    /* 2. Full LUT monotonicity */
    for (uint32_t i = 1u; i < KTZ8866_O81A_LUT_LEN; ++i) {
        if (kKtz8866O81aRemap[i] < kKtz8866O81aRemap[i - 1u]) {
            return -2;
        }
    }
    p++;

    /* 3. 100% normal slider (500 nits) caps STRICTLY at 1930 (never 2047 HBM) */
    if (ktz8866_o81a_nits1616_to_level((int32_t)(500u << 16), false) != KTZ8866_O81A_NORMAL_MAX_REG) {
        return -3;
    }
    p++;

    /* 4. Over-range nits (800 nits) still caps at 1930 when HBM off */
    if (ktz8866_o81a_nits1616_to_level((int32_t)(800u << 16), false) != KTZ8866_O81A_NORMAL_MAX_REG) {
        return -4;
    }
    p++;

    /* 5. 50% slider (140 nits LmidProduct) -> 1509 (bright indoor, exponential compensated) */
    if (ktz8866_o81a_nits1616_to_level((int32_t)(140u << 16), false) != 1509u) {
        return -5;
    }
    p++;

    /* 6. Min positive (2 nits LminProduct) -> 63 */
    if (ktz8866_o81a_nits1616_to_level((int32_t)(2u << 16), false) != 63u) {
        return -6;
    }
    p++;

    /* 7. Roundtrip inverse accuracy <= 2500 millinits across key points */
    static const uint32_t kPts[6] = { 2u, 40u, 140u, 250u, 350u, 500u };
    for (uint32_t i = 0u; i < 6u; ++i) {
        uint16_t reg = ktz8866_o81a_nits1616_to_level((int32_t)(kPts[i] << 16), false);
        uint32_t mn = ktz8866_o81a_level_to_millinits(reg, false);
        uint32_t want = kPts[i] * 1000u;
        uint32_t diff = (mn >= want) ? (mn - want) : (want - mn);
        if (diff > 2500u) {
            return -7;
        }
    }
    p++;

    /* 8. Raw brightness clamp blocks HBM 2047 -> 1930 while preserving normal levels */
    if (ktz8866_o81a_clamp_raw_level(2047u, false) != 1930u ||
        ktz8866_o81a_clamp_raw_level(1302u, false) != 1302u ||
        ktz8866_o81a_clamp_raw_level(0u, false) != 0u) {
        return -8;
    }
    p++;

    /* 9. Opt-in HBM mode unlocks 2047 cleanly */
    if (ktz8866_o81a_nits1616_to_level((int32_t)(500u << 16), true) != 2047u ||
        ktz8866_o81a_clamp_raw_level(2047u, true) != 2047u) {
        return -9;
    }
    p++;

    /* 10. Inverse of 0 and HBM register values stay bounded */
    if (ktz8866_o81a_level_to_millinits(0u, false) != 0u ||
        ktz8866_o81a_level_to_nits1616(0u, false) != 0 ||
        ktz8866_o81a_level_to_millinits(2047u, false) != 500000u ||
        ktz8866_o81a_level_to_nits1616(1930u, false) != (int32_t)(500u << 16)) {
        return -10;
    }
    p++;

    if (out_passed != 0) {
        *out_passed = p;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* VIOLIN_KTZ8866_O81A_CURVE_CORE_H */
