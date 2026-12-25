import QtQuick

Image {
    required property int bookId
    source: {
        const revision = client.coverRevision
        return client.coverUrl(bookId)
    }
    fillMode: Image.PreserveAspectFit
    cache: true
    asynchronous: true
    sourceSize.width: 240
    sourceSize.height: 320
}
