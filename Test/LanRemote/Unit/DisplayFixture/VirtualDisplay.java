package android.hardware.display;

public final class VirtualDisplay {
    public final int width, height, source;
    public int releases;

    VirtualDisplay(int width, int height, int source) {
        this.width = width;
        this.height = height;
        this.source = source;
    }

    public void release() { ++releases; }
}
