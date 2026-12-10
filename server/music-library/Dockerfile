FROM ghcr.nju.edu.cn/xinnan-tech/xiaozhi-esp32-server@sha256:c008cddff83fb5a65d57f2844a6251f7e97af6278682312ecc89c5ba84ace943
WORKDIR /music-app
COPY app.py ./
COPY static ./static
USER 10001:10001
ENTRYPOINT []
CMD ["python", "app.py"]
