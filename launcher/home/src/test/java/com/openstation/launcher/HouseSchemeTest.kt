package com.openstation.launcher

import org.junit.Assert.*
import org.junit.Test

class HouseSchemeTest {
    private fun n(value: Int): ByteArray =
        if (value < 128) byteArrayOf(value.toByte())
        else byteArrayOf((128 or (value and 127)).toByte()) + n(value ushr 7)
    private fun message(field: Int, bytes: ByteArray) = n(field * 8 + 2) + n(bytes.size) + bytes
    private fun text(field: Int, s: String) = message(field,s.toByteArray())
    private fun number(field: Int, value: Int) = n(field*8) + n(value)
    private fun metric(kind: Int, unit: Int, value: Float, error: Boolean = false): ByteArray {
        val bits = value.toRawBits()
        val payload = byteArrayOf(13) + ByteArray(4) { (bits ushr (8*it)).toByte() } +
            number(2,kind) + number(3,unit)
        return message(6, message(4,payload) + if (error) number(6,0) else byteArrayOf())
    }
    private fun device(id: String, name: String, state: Int = 0, props: ByteArray = byteArrayOf()) =
        message(3, text(1,id) + text(2,name) + text(4,"Зал") + number(5,state) +
            text(11,"private-endpoint") + text(12,"private-model") + props)
    private fun home(selected: Boolean, devices: ByteArray) =
        message(1, text(1, "private-home") + number(4,if(selected) 1 else 0) + devices)
    private fun response(scheme: ByteArray) = number(1,1) + message(3,message(2,message(1,scheme)))
    private fun parse(scheme: ByteArray) = HouseScheme.parse(response(scheme))!!

    @Test fun onlyCurrentHouseAndKnownFields() {
        val props = metric(1,1,22.5f) + metric(0,0,45f) + metric(19,0,75f) +
            metric(4,7,5f,true) + metric(24,1,20f) + metric(1,19,12f) + metric(1,1,Float.NaN)
        val hidden = home(false, device("private-other","Не выбрано"))
        val result = parse(hidden + home(true, device("private-id","Датчик",props=props)))
        assertEquals("ok",result.status)
        val data = result.payload!!
        assertEquals(setOf("devices"),data.keys().asSequence().toSet())
        assertFalse(data.toString().contains("private"))
        val items = data.getJSONArray("devices")
        assertEquals(1,items.length())
        val d = items.getJSONObject(0)
        assertEquals(setOf("id","name","room","state","properties"),d.keys().asSequence().toSet())
        assertTrue(d.getString("id").matches(Regex("local_[0-9a-f]{24}")))
        assertEquals("Зал",d.getString("room"))
        assertEquals("Датчик",d.getString("name"))
        assertEquals("online",d.getString("state"))
        val metrics = d.getJSONArray("properties")
        assertEquals(3, metrics.length())
        assertEquals("temperature",metrics.getJSONObject(0).getString("instance"))
        assertEquals(22.5,metrics.getJSONObject(0).getDouble("value"),0.0)
        assertEquals("unit.temperature.celsius",metrics.getJSONObject(0).getString("unit"))
        assertEquals("humidity",metrics.getJSONObject(1).getString("instance"))
        assertEquals("unit.percent",metrics.getJSONObject(1).getString("unit"))
        assertEquals("battery_level",metrics.getJSONObject(2).getString("instance"))
        val renamed = parse(home(false,device("private-id","Другое имя")))
        assertEquals(d.getString("id"),renamed.payload!!.getJSONArray("devices").getJSONObject(0).getString("id"))
    }

    @Test fun staleUnavailableAndUnknownData() {
        val value = metric(4,7,103.2f)
        val items = parse(home(true,device("x","Розетка",1,value) +
            device("y","Нет данных",3,value) + device("z","https://private.example") +
            device("x","Дубликат"))).payload!!.getJSONArray("devices")
        assertEquals(2,items.length())
        assertEquals("offline",items.getJSONObject(0).getString("state"))
        assertEquals("unknown",items.getJSONObject(1).getString("state"))
        for (i in 0..1) assertEquals(0,items.getJSONObject(i).getJSONArray("properties").length())
        val unknown = home(false,device("x","Тест"))
        assertEquals("ambiguous_home",parse(unknown+unknown).status)
        assertNull(parse(message(2,byteArrayOf())).payload)
        assertNull(parse(byteArrayOf()).payload)
        assertNull(HouseScheme.parse(byteArrayOf(8,2,18,0)))
        val malformed = response(unknown)
        assertTrue(runCatching { HouseScheme.parse(malformed.copyOf(malformed.size-1)) }.isFailure)
    }

    @Test fun strictRequestAndReadOnlyWire() {
        for (s in listOf("0","99","12345678901234567890")) assertTrue(HouseSchemeReceiver.REQUEST.matches(s))
        for (s in listOf("-1", "1.2", "../2", "7\n", "a", "", "1".repeat(21)))
            assertFalse(HouseSchemeReceiver.REQUEST.matches(s))
        assertArrayEquals(byteArrayOf(8,1,26,20,10,18,10,14,10,12,10,10) + "IotDevices".toByteArray() +
            byteArrayOf(26,0), HouseScheme.subscribe())
        assertArrayEquals(byteArrayOf(8,2,26,39,10,37,10,14,10,12,10,10) + "IotDevices".toByteArray() +
            byteArrayOf(42,19,10,13) + "UPDATE_SCHEME".toByteArray() + byteArrayOf(18,2,10,0),
            HouseScheme.refresh())
    }
}
