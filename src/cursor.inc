// The mouse pointer. Desktop duplication delivers it apart from the image, so it is drawn on the
// captured frame, on the GPU that owns the display. The pixels below are kept: when only the
// pointer moves, Windows sends no new image and the old place has to be restored.
struct Cursor {
    // The shape texture has two halves: colour with opacity, and below it the bits to invert
    // (the text pointer inverts the screen).
    static constexpr const char *source = R"(
cbuffer Place : register(b0) { int2 origin; int height; int unused; };
Texture2D<float4> below : register(t0);
Texture2D<float4> shape : register(t1);
float4 vs(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float4 ps(float4 position : SV_Position) : SV_Target {
    int2 p = int2(position.xy) - origin;
    float4 colour = shape.Load(int3(p, 0));
    uint3 invert = uint3(shape.Load(int3(p.x, p.y + height, 0)).rgb * 255 + .5);
    uint3 pixel = uint3(lerp(below.Load(int3(p, 0)).rgb, colour.rgb, colour.a) * 255 + .5);
    return float4((pixel ^ invert) / 255.0, 1);
})";
    Com<ID3D11VertexShader> vertex;
    Com<ID3D11PixelShader> pixel;
    Com<ID3D11Buffer> place;
    Com<ID3D11Texture2D> below;
    Com<ID3D11ShaderResourceView> belowView, shapeView;
    Com<ID3D11RenderTargetView> target;
    int width = 0, height = 0; // Of the shape; 0 until Windows has sent one.
    int x = 0, y = 0;          // Top left corner on the captured image, may be outside.
    bool visible = false;
    D3D11_BOX drawn{}; // Restored before the next drawing; empty when nothing is drawn.
    vector<uint8_t> bits;
    static ID3DBlob *compile(const char *entry, const char *model) {
        ID3DBlob *code = nullptr;
        Com<ID3DBlob> errors;
        check(D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, entry, model, 0, 0, &code, &errors.p));
        return code;
    }
    void init(ID3D11Device *d, ID3D11Texture2D *image) {
        // Compiled once, used by every restart of capture.
        static ID3DBlob *vs = compile("vs", "vs_4_0"), *ps = compile("ps", "ps_4_0");
        check(d->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex.p));
        check(d->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel.p));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check(d->CreateBuffer(&bd, nullptr, &place.p));
        check(d->CreateRenderTargetView(image, nullptr, &target.p));
    }
    void setShape(ID3D11Device *d, const DXGI_OUTDUPL_POINTER_SHAPE_INFO &info, const uint8_t *data) {
        const bool mono = info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
        const int w = info.Width, h = mono ? info.Height / 2 : info.Height; // Two masks, one below the other
        width = height = 0;
        if (w <= 0 || h <= 0)
            return;
        vector<unsigned> pixels(size_t(w) * h * 2);
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++) {
                auto &colour = pixels[size_t(j) * w + i], &invert = pixels[size_t(j + h) * w + i];
                if (mono) {
                    auto bit = [&](int row) { return data[row * info.Pitch + i / 8] >> (7 - i % 8) & 1; };
                    if (!bit(j))
                        colour = 0xff000000; // Black, or white after inverting
                    if (bit(j + h))
                        invert = 0xffffff;
                } else {
                    unsigned value;
                    memcpy(&value, data + j * info.Pitch + i * 4, 4);
                    if (info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR)
                        colour = value;
                    else if (value >> 24)
                        invert = value & 0xffffff;
                    else
                        colour = value | 0xff000000;
                }
            }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = 2 * h;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA initial{pixels.data(), UINT(w * 4), 0};
        Com<ID3D11Texture2D> shape, under;
        Com<ID3D11ShaderResourceView> shapeSrv, underSrv;
        check(d->CreateTexture2D(&td, &initial, &shape.p));
        check(d->CreateShaderResourceView(shape.p, nullptr, &shapeSrv.p));
        td.Height = h;
        check(d->CreateTexture2D(&td, nullptr, &under.p));
        check(d->CreateShaderResourceView(under.p, nullptr, &underSrv.p));
        swap(shapeView.p, shapeSrv.p);
        swap(belowView.p, underSrv.p);
        swap(below.p, under.p);
        width = w;
        height = h;
    }
    // Reads what changed with the acquired frame.
    // Call restore() first: a new shape replaces the saved pixels.
    void update(ID3D11Device *d, IDXGIOutputDuplication *dup, const DXGI_OUTDUPL_FRAME_INFO &info) {
        if (info.LastMouseUpdateTime.QuadPart) {
            visible = info.PointerPosition.Visible;
            x = info.PointerPosition.Position.x;
            y = info.PointerPosition.Position.y;
        }
        if (info.PointerShapeBufferSize) {
            bits.resize(info.PointerShapeBufferSize);
            UINT size = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            check(dup->GetFramePointerShape(UINT(bits.size()), bits.data(), &size, &shape));
            setShape(d, shape, bits.data());
        }
    }
    void restore(ID3D11DeviceContext *c, ID3D11Texture2D *image) {
        if (drawn.right > drawn.left) {
            D3D11_BOX from{drawn.left - x, drawn.top - y, 0, drawn.right - x, drawn.bottom - y, 1};
            c->CopySubresourceRegion(image, 0, drawn.left, drawn.top, 0, below.p, 0, &from);
        }
        drawn = {};
    }
    void draw(ID3D11DeviceContext *c, ID3D11Texture2D *image, int imageWidth, int imageHeight) {
        const int left = max(x, 0), top = max(y, 0), right = min(x + width, imageWidth),
                  bottom = min(y + height, imageHeight);
        if (!visible || !width || left >= right || top >= bottom)
            return;
        drawn = {UINT(left), UINT(top), 0, UINT(right), UINT(bottom), 1};
        c->CopySubresourceRegion(below.p, 0, left - x, top - y, 0, image, 0, &drawn);
        int values[4]{x, y, height, 0};
        c->UpdateSubresource(place.p, 0, nullptr, values, 0, 0);
        D3D11_VIEWPORT area{float(left), float(top), float(right - left), float(bottom - top), 0, 1};
        ID3D11ShaderResourceView *views[]{belowView.p, shapeView.p}, *none[2]{};
        c->RSSetViewports(1, &area);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vertex.p, nullptr, 0);
        c->PSSetShader(pixel.p, nullptr, 0);
        c->PSSetConstantBuffers(0, 1, &place.p);
        c->PSSetShaderResources(0, 2, views);
        c->OMSetRenderTargets(1, &target.p, nullptr);
        c->Draw(3, 0);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        c->PSSetShaderResources(0, 2, none);
    }
};
