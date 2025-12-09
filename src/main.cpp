#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <SPIFFS.h>
#include <FS.h>

const char* AP_SSID     = "Central-RH-Server";
const char* AP_PASSWORD = "12345678";

WebServer server(80);

const char* DATA_FILE = "/central_data.bin";

const int   MAX_DATA_POINTS     = 5000;  // samlet max log-punkter
const int   MAX_POINTS_TO_SEND  = 300;   // max punkter til grafer
const int   MAX_NODES           = 16;

// Hver loglinje i SPIFFS
struct DataPoint {
    char   node[12];      // node-id, f.eks. "RH01"
    float  humidity;
    float  temperature;
    float  pressure;
    unsigned long minutesSinceBoot;  // serverens minutter siden boot ved modtagelse
};

struct NodeStatus {
    char id[12];
    unsigned long lastMinutesSinceBoot;
};

// ================= Hjælpere =================

// Læs filen og byg en liste over noder + seneste minutesSinceBoot
int getNodeStatusList(NodeStatus *arr, int maxNodes) {
    for (int i = 0; i < maxNodes; i++) {
        arr[i].id[0] = '\0';
        arr[i].lastMinutesSinceBoot = 0;
    }
    int count = 0;

    File f = SPIFFS.open(DATA_FILE, "r");
    if (!f) return 0;

    DataPoint dp;
    while (f.available() >= (int)sizeof(DataPoint)) {
        f.read((uint8_t*)&dp, sizeof(DataPoint));
        if (dp.node[0] == '\0') continue;

        // find node i array
        int idx = -1;
        for (int i = 0; i < count; i++) {
            if (strncmp(arr[i].id, dp.node, sizeof(arr[i].id)) == 0) {
                idx = i;
                break;
            }
        }

        // hvis ny node
        if (idx == -1 && count < maxNodes) {
            idx = count++;
            strncpy(arr[idx].id, dp.node, sizeof(arr[idx].id) - 1);
            arr[idx].id[sizeof(arr[idx].id) - 1] = '\0';
            arr[idx].lastMinutesSinceBoot = dp.minutesSinceBoot;
        } else if (idx == -1) {
            // ingen plads til flere noder
            continue;
        }

        // opdatér seneste tid
        if (dp.minutesSinceBoot > arr[idx].lastMinutesSinceBoot) {
            arr[idx].lastMinutesSinceBoot = dp.minutesSinceBoot;
        }
    }

    f.close();
    return count;
}

void saveDataPoint(const char* node, float h, float t, float p) {
    DataPoint dp;
    memset(&dp, 0, sizeof(dp));
    strncpy(dp.node, node, sizeof(dp.node) - 1);
    dp.humidity         = h;
    dp.temperature      = t;
    dp.pressure         = p;
    dp.minutesSinceBoot = millis() / 60000UL;

    File f = SPIFFS.open(DATA_FILE, "r");
    int count = 0;
    if (f) {
        count = f.size() / sizeof(DataPoint);
        f.close();
    }

    // ringbuffer: smid ældste hvis fuld
    if (count >= MAX_DATA_POINTS) {
        File src  = SPIFFS.open(DATA_FILE, "r");
        File dest = SPIFFS.open("/tmp.bin", "w");
        if (src && dest) {
            src.seek(sizeof(DataPoint)); // spring første over
            uint8_t buf[sizeof(DataPoint)];
            while (src.available() >= (int)sizeof(DataPoint)) {
                src.read(buf, sizeof(DataPoint));
                dest.write(buf, sizeof(DataPoint));
            }
        }
        if (src)  src.close();
        if (dest) dest.close();
        SPIFFS.remove(DATA_FILE);
        SPIFFS.rename("/tmp.bin", DATA_FILE);
    }

    f = SPIFFS.open(DATA_FILE, "a");
    if (f) {
        f.write((uint8_t*)&dp, sizeof(DataPoint));
        f.close();
        Serial.printf("Saved from %s: RH=%.1f T=%.1f P=%.1f\n", dp.node, h, t, p);
    } else {
        Serial.println("Failed to open data file for append");
    }
}

// ================= HTTP handlers =================

// Forside med node-status
void handleRoot() {
    String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<title>Central RH Server</title>";
    html += "<style>";
    html += "body{background:#111;color:#eee;font-family:Arial,sans-serif;margin:20px;}";
    html += ".btn{display:inline-block;background:#4CAF50;color:#fff;padding:10px 20px;margin:10px 0;text-decoration:none;border-radius:4px;}";
    html += "table{border-collapse:collapse;margin-top:20px;}";
    html += "th,td{border:1px solid #444;padding:4px 8px;font-size:14px;}";
    html += "th{background:#222;}";
    html += "</style></head><body>";

    html += "<h1>Central RH Server</h1>";
    html += "<p>Central logger der modtager data fra alle noder.</p>";
    html += "<a href='/history' class='btn'>Se historik</a>";
    html += "<a href='/csv' class='btn'>Download CSV</a>";

    // total antal datapunkter
    File f = SPIFFS.open(DATA_FILE, "r");
    int totalCount = 0;
    if (f) {
        totalCount = f.size() / sizeof(DataPoint);
        f.close();
    }
    html += "<p>Loggede datapunkter i alt: " + String(totalCount) + "</p>";

    // node-status-tabel
    NodeStatus nodes[MAX_NODES];
    int nodeCount = getNodeStatusList(nodes, MAX_NODES);
    unsigned long nowMin = millis() / 60000UL;

    html += "<h2>Node-status</h2>";
    if (nodeCount == 0) {
        html += "<p>Ingen noder har sendt data endnu.</p>";
    } else {
        html += "<table>";
        html += "<tr><th>Node</th><th>Minutes since last measurement</th></tr>";
        for (int i = 0; i < nodeCount; i++) {
            unsigned long age = 0;
            if (nowMin >= nodes[i].lastMinutesSinceBoot) {
                age = nowMin - nodes[i].lastMinutesSinceBoot;
            }
            html += "<tr><td>";
            html += nodes[i].id;
            html += "</td><td>";
            html += String(age);
            html += "</td></tr>";
        }
        html += "</table>";
    }

    html += "</body></html>";
    server.send(200, "text/html", html);
}

// /ingest - modtager POST fra noder: node=RH01&h=...&t=...&p=...
void handleIngest() {
    if (!server.hasArg("node") || !server.hasArg("h") ||
        !server.hasArg("t") || !server.hasArg("p")) {
        server.send(400, "text/plain", "Missing fields");
        return;
    }
    String node = server.arg("node");
    float  h    = server.arg("h").toFloat();
    float  t    = server.arg("t").toFloat();
    float  p    = server.arg("p").toFloat();

    char nodeBuf[12];
    memset(nodeBuf, 0, sizeof(nodeBuf));
    node.substring(0, sizeof(nodeBuf) - 1).toCharArray(nodeBuf, sizeof(nodeBuf));

    saveDataPoint(nodeBuf, h, t, p);
    server.send(200, "text/plain", "OK");
}

// /csv - fuld CSV
void handleCSV() {
    server.sendHeader("Content-Disposition", "attachment; filename=central_data.csv");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "text/csv", "");

    server.sendContent("Node,MinutesAgo,Humidity (%),Temperature (°C),Pressure (mbar)\n");

    File f = SPIFFS.open(DATA_FILE, "r");
    if (f) {
        unsigned long nowMin = millis() / 60000UL;
        DataPoint dp;
        while (f.available() >= (int)sizeof(DataPoint)) {
            f.read((uint8_t*)&dp, sizeof(DataPoint));
            unsigned long minutesAgo = (nowMin >= dp.minutesSinceBoot)
                                     ? (nowMin - dp.minutesSinceBoot)
                                     : 0;

            String line;
            line.reserve(80);
            line  = dp.node;
            line += ",";
            line += String(minutesAgo);
            line += ",";
            line += String(dp.humidity, 1);
            line += ",";
            line += String(dp.temperature, 1);
            line += ",";
            line += String(dp.pressure, 1);
            line += "\n";
            server.sendContent(line);
        }
        f.close();
    }

    server.sendContent("");
}

// /nodes - liste med unikke node-navne (til dropdown)
void handleNodes() {
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "application/json", "");
    server.sendContent("[");

    File f = SPIFFS.open(DATA_FILE, "r");
    String nodes[MAX_NODES];
    int nodeCount = 0;

    if (f) {
        DataPoint dp;
        while (f.available() >= (int)sizeof(DataPoint)) {
            f.read((uint8_t*)&dp, sizeof(DataPoint));
            String n = String(dp.node);
            if (n.length() == 0) continue;

            bool exists = false;
            for (int i = 0; i < nodeCount; i++) {
                if (nodes[i] == n) {
                    exists = true;
                    break;
                }
            }
            if (!exists && nodeCount < MAX_NODES) {
                nodes[nodeCount++] = n;
            }
        }
        f.close();
    }

    for (int i = 0; i < nodeCount; i++) {
        if (i > 0) server.sendContent(",");
        server.sendContent("\"" + nodes[i] + "\"");
    }

    server.sendContent("]");
    server.sendContent("");
}

// /data - JSON til grafer (optionelt ?node=RH01)
void handleData() {
    String filterNode;
    bool filter = false;
    if (server.hasArg("node")) {
        filterNode = server.arg("node");
        filterNode.trim();
        if (filterNode.length() > 0 && filterNode != "ALL") {
            filter = true;
        }
    }

    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "application/json", "");
    server.sendContent("[");

    File f = SPIFFS.open(DATA_FILE, "r");
    if (f) {
        unsigned long nowMin = millis() / 60000UL;

        // Først: tælle hvor mange matcher
        int matchCount = 0;
        DataPoint dp;

        while (f.available() >= (int)sizeof(DataPoint)) {
            f.read((uint8_t*)&dp, sizeof(DataPoint));
            if (filter && String(dp.node) != filterNode) continue;
            matchCount++;
        }

        int skip = 0;
        if (matchCount > MAX_POINTS_TO_SEND) {
            skip = matchCount - MAX_POINTS_TO_SEND;
        }

        // Anden gennemlæsning: send kun de sidste MAX_POINTS_TO_SEND matches
        f.seek(0);
        bool first = true;
        int seenMatches = 0;

        while (f.available() >= (int)sizeof(DataPoint)) {
            f.read((uint8_t*)&dp, sizeof(DataPoint));
            if (filter && String(dp.node) != filterNode) continue;

            if (seenMatches < skip) {
                seenMatches++;
                continue;
            }
            seenMatches++;

            if (!first) server.sendContent(",");
            first = false;

            unsigned long minutesAgo = (nowMin >= dp.minutesSinceBoot)
                                     ? (nowMin - dp.minutesSinceBoot)
                                     : 0;

            String json;
            json.reserve(120);
            json  = "{";
            json += "\"node\":\"";      json += dp.node;             json += "\",";
            json += "\"minutesAgo\":";  json += String(minutesAgo);  json += ",";
            json += "\"humidity\":";    json += String(dp.humidity, 1);    json += ",";
            json += "\"temperature\":"; json += String(dp.temperature, 1); json += ",";
            json += "\"pressure\":";    json += String(dp.pressure, 1);
            json += "}";
            server.sendContent(json);
        }

        f.close();
    }

    server.sendContent("]");
    server.sendContent("");
}

// /clear - slet alt
void handleClear() {
    bool ok = SPIFFS.remove(DATA_FILE);
    if (ok) {
        Serial.println("All data cleared");
        server.send(200, "text/plain", "Data cleared");
    } else {
        server.send(500, "text/plain", "Failed to clear");
    }
}

// /history - dropdown + 3 grafer, filtrerbar pr. node
void handleHistory() {
    String html = "<!DOCTYPE html><html><head>";
    html += "<meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<title>Central History</title>";
    html += "<style>";
    html += "body{font-family:Arial,sans-serif;background:#1a1a1a;color:#eee;margin:20px;}";
    html += ".button{background:#4CAF50;border:none;color:white;padding:10px 20px;text-decoration:none;display:inline-block;font-size:14px;margin:10px 5px;cursor:pointer;border-radius:4px;}";
    html += "#loading{color:#888;margin:20px 0;}";
    html += ".chart-container{margin:30px 0;}";
    html += "canvas{width:100%;height:250px;background:#2a2a2a;border-radius:8px;display:block;}";
    html += "h2{color:#888;font-size:18px;margin:10px 0;}";
    html += "select{background:#222;color:#eee;border:1px solid #555;border-radius:4px;padding:4px 8px;}";
    html += "</style></head><body>";
    html += "<h1>Central Sensor History</h1>";
    html += "<a href='/' class='button'>Back</a>";
    html += "<a href='/csv' class='button'>Download CSV</a>";
    html += "<button onclick='clearData()' class='button' style='background-color:#f44336;'>Clear All Data</button>";
    html += "<div style='margin-top:10px;'>Node: <select id='nodeSelect'></select></div>";
    html += "<div id='timeinfo' style='margin-top:10px;color:#ccc;font-size:14px;'></div>";
    html += "<div id='loading'>Loading data...</div>";
    html += "<div class='chart-container'><h2>Humidity (%)</h2><canvas id='chart1'></canvas></div>";
    html += "<div class='chart-container'><h2>Temperature (°C)</h2><canvas id='chart2'></canvas></div>";
    html += "<div class='chart-container'><h2>Pressure (mbar)</h2><canvas id='chart3'></canvas></div>";

    html += "<script>";
    html += "let currentNode='ALL';";

    html += "function drawChart(canvasId,data,color,label){";
    html += "  const canvas=document.getElementById(canvasId);";
    html += "  const ctx=canvas.getContext('2d');";
    html += "  const w=canvas.width=canvas.offsetWidth;";
    html += "  const h=canvas.height=250;";
    html += "  const padding=40;";
    html += "  const chartW=w-2*padding;";
    html += "  const chartH=h-2*padding;";
    html += "  ctx.clearRect(0,0,w,h);";
    html += "  if(!data || data.length===0)return;";
    html += "  const min=Math.min(...data);";
    html += "  const max=Math.max(...data);";
    html += "  const range=max-min||1;";
    html += "  ctx.strokeStyle='#444';ctx.lineWidth=1;";
    html += "  for(let i=0;i<5;i++){";
    html += "    ctx.beginPath();";
    html += "    const y=padding+i*chartH/4;";
    html += "    ctx.moveTo(padding,y);ctx.lineTo(w-padding,y);ctx.stroke();";
    html += "  }";
    html += "  ctx.fillStyle='#888';ctx.font='12px Arial';";
    html += "  for(let i=0;i<=4;i++){";
    html += "    const val=(max-i*range/4).toFixed(1);";
    html += "    ctx.fillText(val,5,padding+i*chartH/4+4);";
    html += "  }";
    html += "  ctx.strokeStyle=color;ctx.lineWidth=2;";
    html += "  ctx.beginPath();";
    html += "  data.forEach((v,i)=>{";
    html += "    const x=padding+i*chartW/(data.length-1||1);";
    html += "    const y=padding+chartH-(v-min)*chartH/range;";
    html += "    if(i===0)ctx.moveTo(x,y);else ctx.lineTo(x,y);";
    html += "  });";
    html += "  ctx.stroke();";
    html += "}";

    html += "function clearData(){";
    html += "  if(confirm('Delete all logged data?')){";
    html += "    fetch('/clear',{method:'POST'}).then(()=>location.reload());";
    html += "  }";
    html += "}";

    html += "function fmtTime(t){return t.toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'});}";

    html += "function loadNodes(){";
    html += "  fetch('/nodes').then(r=>r.json()).then(list=>{";
    html += "    const sel=document.getElementById('nodeSelect');";
    html += "    sel.innerHTML='';";
    html += "    let opt=document.createElement('option');";
    html += "    opt.value='ALL'; opt.textContent='ALL'; sel.appendChild(opt);";
    html += "    list.forEach(n=>{";
    html += "      const o=document.createElement('option');";
    html += "      o.value=n; o.textContent=n; sel.appendChild(o);";
    html += "    });";
    html += "    sel.value=currentNode;";
    html += "    sel.onchange=function(){ currentNode=this.value; loadData(); };";
    html += "  }).catch(e=>{console.error('nodes err',e);});";
    html += "}";

    html += "function loadData(){";
    html += "  const loading=document.getElementById('loading');";
    html += "  const timeInfo=document.getElementById('timeinfo');";
    html += "  loading.style.display='block';";
    html += "  timeInfo.textContent='';";
    html += "  let url='/data';";
    html += "  if(currentNode && currentNode!=='ALL'){ url+='?node='+encodeURIComponent(currentNode);}";

    html += "  fetch(url).then(r=>r.json()).then(data=>{";
    html += "    loading.style.display='none';";
    html += "    if(!data || data.length===0){";
    html += "      timeInfo.textContent='No data for this node yet';";
    html += "      ['chart1','chart2','chart3'].forEach(id=>{";
    html += "        const c=document.getElementById(id);";
    html += "        const ctx=c.getContext('2d');";
    html += "        ctx.clearRect(0,0,c.width,c.height);";
    html += "      });";
    html += "      return;";
    html += "    }";
    html += "    const hum=data.map(d=>d.humidity);";
    html += "    const tmp=data.map(d=>d.temperature);";
    html += "    const prs=data.map(d=>d.pressure);";
    html += "    const offs=data.map(d=>d.minutesAgo);";
    html += "    const maxAgo=Math.max(...offs);";
    html += "    const now=new Date();";
    html += "    const start=new Date(now.getTime()-maxAgo*60000);";
    html += "    const labelNode = (currentNode==='ALL') ? 'ALL nodes' : ('Node '+currentNode);";
    html += "    timeInfo.textContent=labelNode+': '+fmtTime(start)+' - '+fmtTime(now)+'  (approx)';";
    html += "    drawChart('chart1',hum,'rgb(75,192,192)','Humidity');";
    html += "    drawChart('chart2',tmp,'rgb(255,99,132)','Temperature');";
    html += "    drawChart('chart3',prs,'rgb(255,205,86)','Pressure');";
    html += "  }).catch(e=>{";
    html += "    loading.textContent='Error loading data: '+e;";
    html += "  });";
    html += "}";

    html += "loadNodes();";
    html += "loadData();";

    html += "</script></body></html>";
    server.send(200, "text/html", html);
}

// ================== SETUP & LOOP ==================

void setup() {
    Serial.begin(115200);
    delay(2000);

    if (!SPIFFS.begin(true)) {
        Serial.println("SPIFFS Mount Failed");
    } else {
        Serial.println("SPIFFS Mounted");
        Serial.printf("Total: %u, Used: %u\n", SPIFFS.totalBytes(), SPIFFS.usedBytes());
    }

    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASSWORD);
    IPAddress ip = WiFi.softAPIP();
    Serial.print("AP IP: ");
    Serial.println(ip);

    server.on("/",        HTTP_GET,  handleRoot);
    server.on("/ingest",  HTTP_POST, handleIngest);
    server.on("/csv",     HTTP_GET,  handleCSV);
    server.on("/nodes",   HTTP_GET,  handleNodes);
    server.on("/data",    HTTP_GET,  handleData);
    server.on("/history", HTTP_GET,  handleHistory);
    server.on("/clear",   HTTP_POST, handleClear);

    server.begin();
    Serial.println("HTTP server started");
}

void loop() {
    server.handleClient();
}
